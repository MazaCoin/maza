// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef MAZA_WALLET_SWAPSTORE_H
#define MAZA_WALLET_SWAPSTORE_H

#include <stdint.h>
#include <string>
#include <vector>

#include <sync.h>
#include <univalue.h>

/**
 * One atomic-swap escrow this wallet is party to.
 *
 * The record is the wallet's own memory of the deal: what was escrowed, who
 * may claim it, when it can be refunded, and whether the preimage is known.
 * It is deliberately separate from the wallet's transaction database -- a swap
 * is an agreement, not a transaction, and losing it must not corrupt the
 * wallet.
 */
struct SwapRecord {
    std::string id;
    std::string role;            // "offer" (we hold the secret) | "accept" (hash supplied)
    std::string status;          // awaiting_funding | locked | claimed | refunded
    std::string target_chain;    // counterparty chain label, informational
    std::string secret_hash;     // 32-byte SHA-256, hex
    std::string secret;          // 32-byte preimage, hex; only ever set for our own offer
    std::string cp_pubkey;       // counterparty pubkey as supplied, hex
    std::string claim_pubkey;    // key that may claim with the secret, hex
    std::string our_branch;      // "claim" | "refund" -- which branch this wallet can sign
    std::string refund_pubkey;   // our refund pubkey, hex
    std::string refund_address;  // our P2PKH refund destination
    std::string redeem_hex;      // escrow redeem script
    std::string address;         // escrow P2SH address to fund
    std::string amount;          // decimal string, MAZA
    int64_t satoshis = 0;
    int64_t locktime = 0;        // block height the refund branch becomes spendable
    std::string funding_txid;
    int64_t funding_vout = -1;
    int64_t funding_height = 0;
    int64_t created_ts = 0;
    int64_t updated_ts = 0;

    UniValue ToJSON() const;
    static SwapRecord FromJSON(const UniValue& v);
};

/**
 * JSON-file backed swap records.
 *
 * Writes go to a temporary file and are renamed over the target, so an
 * interrupted save can never leave a half-written file that would lose every
 * escrow the wallet is tracking.
 */
class SwapStore
{
public:
    explicit SwapStore(std::string path);

    bool Load();
    bool Save() const;

    bool Add(const SwapRecord& rec);
    bool Update(const SwapRecord& rec);
    SwapRecord* Get(const std::string& id);
    std::vector<SwapRecord> List() const;

    const std::string& Path() const { return m_path; }

    /** Fresh swap id, e.g. "swp1a2b3c...". */
    static std::string NewId();

private:
    SwapRecord* Find(const std::string& id);

    // RPC handlers run on multiple threads, so every access to the record vector
    // is serialised. A SwapRecord* from Get() is only valid until the next call
    // that mutates the store; callers copy what they need before releasing.
    mutable CCriticalSection cs_swaprecords;
    std::string m_path;
    std::vector<SwapRecord> m_records;
};

#endif // MAZA_WALLET_SWAPSTORE_H
