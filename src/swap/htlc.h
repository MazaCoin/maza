// MAZA atomic-swap HTLC primitives for the core wallet.
//
// The redeem script built here is byte-identical to the one the MazaPay
// engine (mazapay/swapbase.py) and the mobile wallet
// (crypto/Htlc.java) produce, and the unit test pins the same vectors in all
// three. A disagreement makes an escrow unspendable, so the vectors are the
// contract, not an implementation detail.
//
// Script shape:
//   OP_IF OP_SHA256 <secretHash> OP_EQUALVERIFY <claimPub> OP_CHECKSIG
//   OP_ELSE <locktime> OP_CHECKLOCKTIMEVERIFY OP_DROP <refundPub> OP_CHECKSIG
//   OP_ENDIF
//
// Claim scriptSig:   <sig> <secret> OP_1 <redeemScript>
// Refund scriptSig:  <sig> OP_0 <redeemScript>
//
// The selector is pushed LAST, immediately before the redeem script: a P2SH
// spend pops the redeem script off the stack first, so the opcode underneath it
// is what OP_IF tests.
//
// MAZA is not Bitcoin: the P2SH base58 version byte comes from this chain's
// chainparams (9), never a hardcoded Bitcoin constant.

#ifndef MAZA_SWAP_HTLC_H
#define MAZA_SWAP_HTLC_H

#include "pubkey.h"
#include "script/script.h"
#include "script/standard.h"

#include <stdint.h>
#include <string>
#include <vector>

namespace htlc {

/** Build the escrow redeem script. secretHash is 32 bytes (SHA-256). */
CScript BuildRedeemScript(const std::vector<unsigned char>& secretHash,
                          const CPubKey& claimPubkey,
                          const CPubKey& refundPubkey,
                          int64_t locktime);

/** P2SH script ID (hash160 of the redeem script). */
CScriptID ScriptIDFor(const CScript& redeemScript);

/** Base58 P2SH address for the escrow, using this chain's prefix. */
std::string P2SHAddress(const CScript& redeemScript);

/** The P2SH scriptPubKey: OP_HASH160 <20-byte id> OP_EQUAL. */
CScript P2SHScriptPubKey(const CScript& redeemScript);

/** scriptSig that spends the claim branch and reveals the preimage. */
CScript ClaimScriptSig(const std::vector<unsigned char>& derSig,
                       const std::vector<unsigned char>& secret,
                       const CScript& redeemScript);

/** scriptSig that spends the refund branch (valid only at/after locktime). */
CScript RefundScriptSig(const std::vector<unsigned char>& derSig,
                        const CScript& redeemScript);

/**
 * True when scriptSig is a claim spend whose revealed preimage hashes to
 * secretHash; the preimage is written to secretOut.
 */
bool ExtractClaimSecret(const CScript& scriptSig,
                        const std::vector<unsigned char>& secretHash,
                        std::vector<unsigned char>& secretOut);

/** True when scriptSig is the refund branch for this redeem script. */
bool IsRefundSpend(const CScript& scriptSig, const CScript& redeemScript);

} // namespace htlc

#endif // MAZA_SWAP_HTLC_H
