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
    // The branch selector must be pushed LAST, immediately before the redeem
    // script: a P2SH spend pops the redeem script off the stack first, so the
    // opcode underneath it is what OP_IF tests. Pushing the selector first makes
    // OP_IF test the signature instead, taking the claim branch with the
    // signature as the preimage and failing OP_EQUALVERIFY.
    CScript script;
    script << derSig << secret << OP_1 << ToByteVector(redeemScript);
    return script;
}

CScript RefundScriptSig(const std::vector<unsigned char>& derSig,
                        const CScript& redeemScript)
{
    // See ClaimScriptSig: the selector goes immediately before the redeem script.
    CScript script;
    script << derSig << OP_0 << ToByteVector(redeemScript);
    return script;
}

bool ExtractClaimSecret(const CScript& scriptSig,
                        const std::vector<unsigned char>& secretHash,
                        std::vector<unsigned char>& secretOut)
{
    CheckSecretHash(secretHash);

    // Layout: <sig> <secret> OP_1 <redeemScript>. Parse the whole script, since
    // the selector sits second to last, immediately before the redeem push.
    std::vector<std::pair<opcodetype, std::vector<unsigned char>>> ops;
    CScript::const_iterator pc = scriptSig.begin();
    const CScript::const_iterator end = scriptSig.end();
    opcodetype opcode;
    std::vector<unsigned char> pushed;
    // A failing GetOp means a malformed or truncated push. Ending the loop on
    // that (instead of looping to the end) would classify a script with valid
    // leading pushes and garbage trailing bytes as a clean claim.
    while (pc < end) {
        if (!scriptSig.GetOp(pc, opcode, pushed)) return false;
        ops.emplace_back(opcode, pushed);
    }
    // Fixed shape: <sig> <32-byte secret> OP_1 <redeemScript>. The size check is
    // exact and the preimage is pinned at index 1, so a script with extra
    // 32-byte padding cannot be read as a claim.
    if (ops.size() != 4) return false;
    if (ops[2].first != OP_1) return false;
    if (ops[1].second.size() != 32) return false;
    if (ops[0].second.empty()) return false;

    // Only the pinned secret position is considered.
    {
        const std::vector<unsigned char>& candidate = ops[1].second;
        unsigned char digest[32];
        CSHA256().Write(candidate.data(), candidate.size()).Finalize(digest);
        if (std::equal(secretHash.begin(), secretHash.end(), digest)) {
            secretOut = candidate;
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

    // Layout: <sig> OP_0 <redeemScript>. The selector is the op immediately
    // before the redeem push, not the first one.
    std::vector<std::pair<opcodetype, std::vector<unsigned char>>> ops;
    const CScript::const_iterator end = scriptSig.end();
    while (pc < end) {
        // Malformed trailing bytes must not be read as a clean refund script.
        if (!scriptSig.GetOp(pc, opcode, pushed)) return false;
        ops.emplace_back(opcode, pushed);
    }
    // Fixed shape: <sig> OP_0 <redeemScript>.
    if (ops.size() != 3) return false;
    if (ops[1].first != OP_0) return false;
    const std::vector<unsigned char>& last = ops.back().second;

    const std::vector<unsigned char> redeem = Bytes(redeemScript);
    return last.size() == redeem.size()
        && std::equal(last.begin(), last.end(), redeem.begin());
}

} // namespace htlc
