// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// The vectors here are the cross-implementation contract: the MazaPay engine
// (mazapay/tests/test_swaps.py) and the mobile wallet
// (android/src/com/mazawallet/crypto/SelfTest.java) assert the same values. If
// this test changes, an escrow funded by one implementation could become
// unspendable by another, so keep all three in step.

#include "swap/htlc.h"

#include "chainparams.h"
#include "chainparamsbase.h"
#include "crypto/sha256.h"
#include "utilstrencodings.h"

#include <boost/test/unit_test.hpp>

#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::vector<unsigned char> Sha256Of(const std::vector<unsigned char>& in)
{
    std::vector<unsigned char> out(32);
    CSHA256().Write(in.data(), in.size()).Finalize(out.data());
    return out;
}

std::vector<unsigned char> Sha256Of(const std::string& in)
{
    return Sha256Of(std::vector<unsigned char>(in.begin(), in.end()));
}

std::vector<unsigned char> CompressedKey(unsigned char header, unsigned char fill)
{
    std::vector<unsigned char> key(33, fill);
    key[0] = header;
    return key;
}

struct Fixture {
    Fixture()
    {
        SelectParams(CBaseChainParams::MAIN);
        secret = Sha256Of(std::string("preimage"));
        hash = Sha256Of(secret);
        claimPub = CPubKey(CompressedKey(0x02, 0xaa));
        refundPub = CPubKey(CompressedKey(0x03, 0xbb));
        redeem = htlc::BuildRedeemScript(hash, claimPub, refundPub, 900000);
    }

    std::vector<unsigned char> secret;
    std::vector<unsigned char> hash;
    CPubKey claimPub;
    CPubKey refundPub;
    CScript redeem;
};

} // anonymous namespace

BOOST_AUTO_TEST_SUITE(htlc_tests)

BOOST_AUTO_TEST_CASE(htlc_redeem_script_matches_other_implementations)
{
    Fixture f;

    BOOST_CHECK_EQUAL(HexStr(f.secret),
        "107661134f21fc7c02223d50ab9eb3600bc3ffc3712423a1e47bb1f9a9dbf55f");
    BOOST_CHECK_EQUAL(HexStr(f.hash),
        "6c60f404f8167a38fc70eaf8aa17ac351023bef86bcb9d1086a19afe95bd5333");

    const std::string redeemHex = HexStr(f.redeem);
    BOOST_CHECK_EQUAL(redeemHex,
        "63a8206c60f404f8167a38fc70eaf8aa17ac351023bef86bcb9d1086a19afe95"
        "bd5333882102aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "aaaaaaaaaaaaac6703a0bb0db1752103bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbac68");

    // The locktime must be the minimal script number for 900000.
    BOOST_CHECK(redeemHex.find("6703a0bb0db175") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(htlc_p2sh_uses_maza_prefix_and_shape)
{
    Fixture f;

    const std::string address = htlc::P2SHAddress(f.redeem);
    BOOST_CHECK_EQUAL(address, "525scWhzWCxfzpQyLuhhyfJJWQTULbGXh3");

    const CScript spk = htlc::P2SHScriptPubKey(f.redeem);
    const std::string spkHex = HexStr(spk);
    BOOST_CHECK_EQUAL(spkHex, "a914fcc13870bd14e4f218596def48a758c9ff7771a987");

    // P2SH is a914<20>87. The P2PKH shape 76a914<20>88ac would silently send
    // funds to an unspendable script, so assert it cannot appear here.
    BOOST_CHECK_EQUAL(spk.size(), 23u);
    BOOST_CHECK_EQUAL(spkHex.substr(0, 4), "a914");
    BOOST_CHECK_EQUAL(spkHex.substr(spkHex.size() - 2), "87");
    BOOST_CHECK(spkHex.find("76a914") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(htlc_claim_reveals_the_secret)
{
    Fixture f;
    const std::vector<unsigned char> sig(70, 0x45);
    const CScript claimSig = htlc::ClaimScriptSig(sig, f.secret, f.redeem);

    std::vector<unsigned char> extracted;
    BOOST_CHECK(htlc::ExtractClaimSecret(claimSig, f.hash, extracted));
    BOOST_CHECK_EQUAL_COLLECTIONS(extracted.begin(), extracted.end(), f.secret.begin(), f.secret.end());

    // A spend against a different hash reveals nothing.
    std::vector<unsigned char> wrongHash = f.hash;
    wrongHash[0] ^= 0xff;
    BOOST_CHECK(!htlc::ExtractClaimSecret(claimSig, wrongHash, extracted));

    // A tampered preimage does not satisfy the hash.
    std::vector<unsigned char> tampered = f.secret;
    tampered[5] ^= 0x01;
    const CScript tamperedSig = htlc::ClaimScriptSig(sig, tampered, f.redeem);
    BOOST_CHECK(!htlc::ExtractClaimSecret(tamperedSig, f.hash, extracted));
}

BOOST_AUTO_TEST_CASE(htlc_refund_branch_is_distinguished)
{
    Fixture f;
    const std::vector<unsigned char> sig(70, 0x45);
    const CScript claimSig = htlc::ClaimScriptSig(sig, f.secret, f.redeem);
    const CScript refundSig = htlc::RefundScriptSig(sig, f.redeem);

    BOOST_CHECK(htlc::IsRefundSpend(refundSig, f.redeem));
    BOOST_CHECK(!htlc::IsRefundSpend(claimSig, f.redeem));

    std::vector<unsigned char> extracted;
    BOOST_CHECK(!htlc::ExtractClaimSecret(refundSig, f.hash, extracted));

    // A refund of a different escrow is not this escrow's refund.
    const CScript other = htlc::BuildRedeemScript(f.hash, f.refundPub, f.claimPub, 900000);
    BOOST_CHECK(!htlc::IsRefundSpend(refundSig, other));
}

BOOST_AUTO_TEST_CASE(htlc_rejects_selector_in_the_wrong_position)
{
    // Regression: the selector used to be pushed first, which makes OP_IF test
    // the signature instead of the selector and fails OP_EQUALVERIFY on chain.
    // Both parsers must reject that layout rather than describe it as a valid
    // claim or refund.
    Fixture f;
    const std::vector<unsigned char> sig(70, 0x45);

    CScript legacyClaim;
    legacyClaim << OP_1 << sig << f.secret << ToByteVector(f.redeem);
    std::vector<unsigned char> extracted;
    BOOST_CHECK(!htlc::ExtractClaimSecret(legacyClaim, f.hash, extracted));
    BOOST_CHECK(!htlc::IsRefundSpend(legacyClaim, f.redeem));

    CScript legacyRefund;
    legacyRefund << OP_0 << sig << ToByteVector(f.redeem);
    BOOST_CHECK(!htlc::IsRefundSpend(legacyRefund, f.redeem));
    BOOST_CHECK(!htlc::ExtractClaimSecret(legacyRefund, f.hash, extracted));

    // The correct layouts still parse.
    const CScript goodClaim = htlc::ClaimScriptSig(sig, f.secret, f.redeem);
    const CScript goodRefund = htlc::RefundScriptSig(sig, f.redeem);
    BOOST_CHECK(htlc::ExtractClaimSecret(goodClaim, f.hash, extracted));
    BOOST_CHECK(htlc::IsRefundSpend(goodRefund, f.redeem));
}

BOOST_AUTO_TEST_CASE(htlc_rejects_truncated_scripts)
{
    // A truncated or empty script must never be read as a valid branch: a
    // false positive here would let a wallet record a spend it cannot see.
    Fixture f;
    std::vector<unsigned char> extracted;
    const CScript empty;
    BOOST_CHECK(!htlc::ExtractClaimSecret(empty, f.hash, extracted));
    BOOST_CHECK(!htlc::IsRefundSpend(empty, f.redeem));

    const CScript goodClaim = htlc::ClaimScriptSig(std::vector<unsigned char>(70, 0x45), f.secret, f.redeem);
    CScript truncated(goodClaim.begin(), goodClaim.begin() + goodClaim.size() / 2);
    BOOST_CHECK(!htlc::ExtractClaimSecret(truncated, f.hash, extracted));

    // A valid prefix plus a truncated trailing push is malformed. The parser
    // must not stop at the failure and call the leading pushes a clean script.
    std::vector<unsigned char> bytes(goodClaim.begin(), goodClaim.end());
    bytes.push_back(0x05);   // push 5 bytes...
    bytes.push_back(0xaa);   // ...but only 2 follow
    bytes.push_back(0xbb);
    const CScript badTail(bytes.begin(), bytes.end());
    BOOST_CHECK(!htlc::ExtractClaimSecret(badTail, f.hash, extracted));

    // Build from one object: iterators from two separate temporaries would be a
    // range over unrelated storage.
    const CScript goodRefund = htlc::RefundScriptSig(std::vector<unsigned char>(70, 0x45), f.redeem);
    std::vector<unsigned char> rbytes(goodRefund.begin(), goodRefund.end());
    rbytes.push_back(0x4c);  // OP_PUSHDATA1 with no length byte
    const CScript badRefundTail(rbytes.begin(), rbytes.end());
    BOOST_CHECK(!htlc::IsRefundSpend(badRefundTail, f.redeem));
}

BOOST_AUTO_TEST_CASE(htlc_rejects_malformed_escrows)
{
    Fixture f;

    BOOST_CHECK_THROW(htlc::BuildRedeemScript(std::vector<unsigned char>(31, 0x11), f.claimPub, f.refundPub, 900000),
                      std::invalid_argument);

    const CPubKey uncompressed(std::vector<unsigned char>(65, 0x04));
    BOOST_CHECK_THROW(htlc::BuildRedeemScript(f.hash, uncompressed, f.refundPub, 900000),
                      std::invalid_argument);

    BOOST_CHECK_THROW(htlc::BuildRedeemScript(f.hash, f.claimPub, f.refundPub, 0),
                      std::invalid_argument);

    BOOST_CHECK_THROW(htlc::ClaimScriptSig(std::vector<unsigned char>(70, 0x45), std::vector<unsigned char>(16, 0x01), f.redeem),
                      std::invalid_argument);
}

BOOST_AUTO_TEST_SUITE_END()
