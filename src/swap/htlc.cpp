// MAZA atomic-swap HTLC primitives for the core wallet. See htlc.h.

#include "swap/htlc.h"

#include "base58.h"
#include "crypto/sha256.h"
#include "script/standard.h"
#include "utilstrencodings.h"

#include <algorithm>
#include <stdexcept>

namespace htlc {

namespace {

void CheckSecretHash(const std::vector<unsigned char>& secretHash)
{
    if (secretHash.size() != 32) {
        throw std::invalid_argument("secret hash must be 32 bytes (SHA-256)");
    }
}

void CheckCompressedPubkey(const CPubKey& pubkey, const char* label)
{
    // Structural check only: CPubKey::IsFullyValid() would need an ECC
    // context, and these primitives must work before ECC_Start().
    if (!pubkey.IsValid() || pubkey.size() != 33) {
        throw std::invalid_argument(std::string(label) + " must be a 33-byte compressed public key");
    }
    const unsigned char header = *pubkey.begin();
    if (header != 0x02 && header != 0x03) {
        throw std::invalid_argument(std::string(label) + " must be a compressed public key (02/03 header)");
    }
}

std::vector<unsigned char> Bytes(const CPubKey& pubkey)
{
    return std::vector<unsigned char>(pubkey.begin(), pubkey.end());
}

std::vector<unsigned char> Bytes(const CScript& script)
{
    return std::vector<unsigned char>(script.begin(), script.end());
}

} // anonymous namespace

CScript BuildRedeemScript(const std::vector<unsigned char>& secretHash,
                          const CPubKey& claimPubkey,
                          const CPubKey& refundPubkey,
                          int64_t locktime)
{
    CheckSecretHash(secretHash);
    CheckCompressedPubkey(claimPubkey, "claim pubkey");
    CheckCompressedPubkey(refundPubkey, "refund pubkey");
    if (locktime <= 0 || locktime > 0x7fffffff) {
        throw std::invalid_argument("locktime must be a positive block height below 2^31");
    }

    CScript script;
    script << OP_IF
           << OP_SHA256 << secretHash
           << OP_EQUALVERIFY
           << Bytes(claimPubkey) << OP_CHECKSIG
           << OP_ELSE
           << locktime
           << OP_CHECKLOCKTIMEVERIFY << OP_DROP
           << Bytes(refundPubkey) << OP_CHECKSIG
           << OP_ENDIF;
    return script;
}

CScriptID ScriptIDFor(const CScript& redeemScript)
{
    return CScriptID(redeemScript);
}

std::string P2SHAddress(const CScript& redeemScript)
{
    // EncodeDestination reads the P2SH base58 prefix from chainparams, so the
    // address carries MAZA's version byte (9), not Bitcoin's.
    return EncodeDestination(ScriptIDFor(redeemScript));
}

CScript P2SHScriptPubKey(const CScript& redeemScript)
{
    CScript script;
    script << OP_HASH160 << ToByteVector(ScriptIDFor(redeemScript)) << OP_EQUAL;
    return script;
}

CScript ClaimScriptSig(const std::vector<unsigned char>& derSig,
                       const std::vector<unsigned char>& secret,
                       const CScript& redeemScript)
{
    if (secret.size() != 32) {
        throw std::invalid_argument("secret must be 32 bytes");
    }
    CScript script;
    script << OP_1 << derSig << secret << ToByteVector(redeemScript);
    return script;
}

CScript RefundScriptSig(const std::vector<unsigned char>& derSig,
                        const CScript& redeemScript)
{
    CScript script;
    script << OP_0 << derSig << ToByteVector(redeemScript);
    return script;
}

bool ExtractClaimSecret(const CScript& scriptSig,
                        const std::vector<unsigned char>& secretHash,
                        std::vector<unsigned char>& secretOut)
{
    CheckSecretHash(secretHash);

    CScript::const_iterator pc = scriptSig.begin();
    opcodetype opcode;
    std::vector<unsigned char> pushed;

    // The claim branch is selected by OP_1; anything else is not a claim.
    if (!scriptSig.GetOp(pc, opcode, pushed) || opcode != OP_1) {
        return false;
    }

    while (scriptSig.GetOp(pc, opcode, pushed)) {
        if (pushed.size() != 32) continue;
        unsigned char digest[32];
        CSHA256().Write(pushed.data(), pushed.size()).Finalize(digest);
        if (std::equal(secretHash.begin(), secretHash.end(), digest)) {
            secretOut = pushed;
            return true;
        }
    }
    return false;
}

bool IsRefundSpend(const CScript& scriptSig, const CScript& redeemScript)
{
    CScript::const_iterator pc = scriptSig.begin();
    opcodetype opcode;
    std::vector<unsigned char> pushed;

    // The refund branch is selected by OP_0.
    if (!scriptSig.GetOp(pc, opcode, pushed) || opcode != OP_0) {
        return false;
    }

    std::vector<unsigned char> last;
    while (scriptSig.GetOp(pc, opcode, pushed)) {
        if (!pushed.empty()) last = pushed;
    }

    const std::vector<unsigned char> redeem = Bytes(redeemScript);
    return last.size() == redeem.size()
        && std::equal(last.begin(), last.end(), redeem.begin());
}

} // namespace htlc
