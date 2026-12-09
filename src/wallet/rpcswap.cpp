// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// Wallet-side atomic-swap commands.
//
// The node-level commands in src/rpc/swap.cpp compute and inspect escrow
// scripts. These ones act with the wallet's keys: they mint the branch key,
// fund the escrow, and sign the claim or refund. That is what makes `maza-cli
// swap...` a complete MAZA-leg swap wallet rather than a script calculator.
//
// Roles:
//   offer  — we generate the secret, the counterparty claims our escrow, and
//            we may refund after the locktime.
//   accept — the counterparty supplied the secret hash, the counterparty
//            claims our escrow, and we may refund after the locktime.
//   claim  — the counterparty funds the escrow and holds the refund branch;
//            we hold the claim branch and spend it once the secret is known.
//
// Self-custody is preserved: keys never leave the wallet, and only a signed
// transaction reaches the network.

#include "wallet/rpcswap.h"

#include "base58.h"
#include "coins.h"
#include "consensus/validation.h"
#include "core_io.h"
#include "crypto/sha256.h"
#include "init.h"
#include "keystore.h"
#include "net.h"
#include "random.h"
#include "rpc/server.h"
#include "script/interpreter.h"
#include "script/sign.h"
#include "script/standard.h"
#include "swap/htlc.h"
#include "txmempool.h"
#include "util.h"
#include "utilstrencodings.h"
#include "utiltime.h"
#include "validation.h"
#include "wallet/coincontrol.h"
#include "wallet/rpcwallet.h"
#include "wallet/swapstore.h"
#include "wallet/wallet.h"

#include <univalue.h>

#include <set>

#include <stdexcept>
#include <string>
#include <vector>

namespace {

// 288 blocks is roughly two days on MAZA's cadence: long enough for a
// counterparty to claim, short enough that a stuck swap is not a lost one.
const int64_t DEFAULT_REFUND_BLOCKS = 288;
const CAmount DEFAULT_SWAP_FEE = 20000;

SwapStore& GetSwapStore()
{
    static SwapStore store((GetDataDir() / "swaps.json").string());
    static bool loaded = false;
    if (!loaded) {
        if (!store.Load()) {
            throw JSONRPCError(RPC_WALLET_ERROR, "swap store is unreadable: " + store.Path());
        }
        loaded = true;
    }
    return store;
}

SwapRecord& RequireSwap(SwapStore& store, const std::string& id)
{
    SwapRecord* rec = store.Get(id);
    if (rec == nullptr) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "no swap with id " + id);
    }
    return *rec;
}

void SaveStore(SwapStore& store)
{
    if (!store.Save()) {
        throw JSONRPCError(RPC_WALLET_ERROR, "could not write " + store.Path());
    }
}

std::vector<unsigned char> HexArg(const UniValue& value, const std::string& name)
{
    if (!value.isStr()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, name + " must be a hex string");
    }
    const std::string hex = value.get_str();
    if (!IsHex(hex)) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, name + " must be hex");
    }
    return ParseHex(hex);
}

CScript RedeemOf(const SwapRecord& rec)
{
    const std::vector<unsigned char> raw = ParseHex(rec.redeem_hex);
    return CScript(raw.begin(), raw.end());
}

/** Take a key from the pool, record it in the address book, return it. */
CPubKey OurKey(CWallet* pwallet, const std::string& label, std::string& addressOut)
{
    CPubKey key;
    if (!pwallet->GetKeyFromPool(key, false)) {
        throw JSONRPCError(RPC_WALLET_KEYPOOL_RAN_OUT, "keypool ran out");
    }
    const CKeyID keyid = key.GetID();
    const CTxDestination dest = keyid;
    pwallet->SetAddressBook(dest, label, "receive");
    addressOut = EncodeDestination(dest);
    return key;
}

/** Build, sign and broadcast a spend of the escrow. */
UniValue SpendEscrow(CWallet* pwallet, SwapStore& store, SwapRecord& rec, bool claim,
                     const std::vector<unsigned char>& secret, CAmount fee)
{
    if (rec.funding_txid.empty() || rec.funding_vout < 0) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "swap is not funded");
    }
    if (rec.status == "claimed" || rec.status == "refunded") {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "swap is already " + rec.status);
    }
    if (claim) {
        if (secret.size() != 32) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "secret must be 32 bytes");
        }
        // Check the preimage ourselves: an incorrect secret still produces a
        // well-formed transaction, and only consensus would reject it.
        unsigned char digest[32];
        CSHA256().Write(secret.data(), secret.size()).Finalize(digest);
        const std::vector<unsigned char> expected = ParseHex(rec.secret_hash);
        if (expected.size() != 32 || !std::equal(expected.begin(), expected.end(), digest)) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "secret does not hash to this swap's secret_hash");
        }
    }
    if (!claim && chainActive.Height() < rec.locktime) {
        throw JSONRPCError(RPC_INVALID_PARAMETER,
                           strprintf("refund is not spendable until height %d (now %d)",
                                     rec.locktime, chainActive.Height()));
    }

    const COutPoint outpoint(uint256S(rec.funding_txid), static_cast<uint32_t>(rec.funding_vout));
    Coin coin;
    if (!pcoinsTip->GetCoin(outpoint, coin) || coin.IsSpent()) {
        // Not in the UTXO set: either the escrow is still unconfirmed, or it was
        // already spent. Tell those apart before refusing, because a claim or
        // refund of a just-funded escrow is legitimate.
        CTransactionRef fundingTx;
        uint256 fundingBlock;
        if (!GetTransaction(uint256S(rec.funding_txid), fundingTx, Params().GetConsensus(), fundingBlock, true)) {
            fundingTx = mempool.get(uint256S(rec.funding_txid));
        }
        if (!fundingTx) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "escrow funding transaction is unknown");
        }
        LOCK(mempool.cs);
        for (const auto& entry : mempool.mapTx) {
            for (const CTxIn& in : entry.GetTx().vin) {
                if (in.prevout == outpoint) {
                    throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "escrow output is already being spent");
                }
            }
        }
    }

    const CScript redeem = RedeemOf(rec);
    if (fee <= 0 || rec.satoshis - fee <= 0) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "escrow value does not cover the spend fee");
    }

    std::string payout = rec.refund_address;
    if (claim) {
        // Proceeds of a claim go to a wallet address we control.
        std::string fresh;
        OurKey(pwallet, "swap-claim-payout", fresh);
        payout = fresh;
    }
    const CTxDestination dest = DecodeDestination(payout);
    if (!IsValidDestination(dest)) {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "payout address is not valid");
    }

    CMutableTransaction mtx;
    mtx.nVersion = 1;
    // A refund must be non-final so the CLTV in the redeem script can apply;
    // a claim is final and has no locktime.
    mtx.vin.emplace_back(outpoint, CScript(), claim ? 0xFFFFFFFF : 0xFFFFFFFE);
    mtx.nLockTime = claim ? 0 : static_cast<uint32_t>(rec.locktime);
    mtx.vout.emplace_back(rec.satoshis - fee, GetScriptForDestination(dest));

    const std::vector<unsigned char> ourPubBytes = ParseHex(rec.our_branch == "claim" ? rec.claim_pubkey : rec.refund_pubkey);
    const CPubKey ourPub(ourPubBytes);
    if (!ourPub.IsValid()) {
        throw JSONRPCError(RPC_WALLET_ERROR, "stored branch pubkey is not usable");
    }

    MutableTransactionSignatureCreator creator(pwallet, &mtx, 0, static_cast<CAmount>(rec.satoshis), SIGHASH_ALL);
    std::vector<unsigned char> sig;
    if (!creator.CreateSig(sig, ourPub.GetID(), redeem, SIGVERSION_BASE)) {
        throw JSONRPCError(RPC_WALLET_ERROR, "wallet could not sign the escrow branch");
    }
    mtx.vin[0].scriptSig = claim ? htlc::ClaimScriptSig(sig, secret, redeem)
                                 : htlc::RefundScriptSig(sig, redeem);

    CTransactionRef tx = MakeTransactionRef(std::move(mtx));
    CWalletTx wtx(pwallet, tx);
    CReserveKey reservekey(pwallet);
    CValidationState state;
    if (!pwallet->CommitTransaction(wtx, reservekey, g_connman.get(), state)) {
        throw JSONRPCError(RPC_WALLET_ERROR, "broadcast rejected: " + state.GetRejectReason());
    }

    // CommitTransaction logs and swallows a mempool rejection (it returns true
    // regardless), so confirm the spend actually landed before recording it.
    if (!mempool.exists(tx->GetHash())) {
        const CWalletTx* mined = pwallet->GetWalletTx(tx->GetHash());
        if (mined == nullptr || mined->GetDepthInMainChain() <= 0) {
            throw JSONRPCError(RPC_WALLET_ERROR,
                               "the spend did not enter the mempool; the swap record is unchanged");
        }
    }

    rec.status = claim ? "claimed" : "refunded";
    if (claim) rec.secret = HexStr(secret);
    rec.updated_ts = GetTime();
    store.Update(rec);
    SaveStore(store);

    UniValue out = rec.ToJSON();
    out.pushKV("spend_txid", tx->GetHash().GetHex());
    return out;
}

} // anonymous namespace

UniValue swapcreate(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() < 4 || request.params.size() > 6) {
        throw std::runtime_error(
            "swapcreate \"role\" \"target_chain\" \"cp_pubkey\" amount ( \"secret_hash\" refund_blocks )\n"
            "\nCreate a MAZA atomic-swap escrow and record it in this wallet.\n"
            "\nArguments:\n"
            "1. \"role\"         (string, required) offer | accept | claim\n"
            "2. \"target_chain\" (string, required) counterparty chain label, e.g. BTC\n"
            "3. \"cp_pubkey\"    (string, required) counterparty 33-byte compressed pubkey, hex.\n"
            "                    For offer/accept this is their CLAIM key; for claim it is their REFUND key.\n"
            "4. amount          (numeric or string, required) MAZA to escrow\n"
            "5. \"secret_hash\"  (string, required for accept and claim) the 32-byte SHA-256, hex\n"
            "6. refund_blocks   (numeric, optional, default 288) blocks until our refund is spendable\n"
            "\nResult: the swap record. For role 'offer' the generated secret is returned once.\n"
            "\nExamples:\n"
            + HelpExampleCli("swapcreate", "\"offer\" \"BTC\" \"02aa...\" 1.5")
            + HelpExampleRpc("swapcreate", "\"offer\", \"BTC\", \"02aa...\", 1.5")
        );
    }

    const std::string role = request.params[0].get_str();
    if (role != "offer" && role != "accept" && role != "claim") {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "role must be offer, accept or claim");
    }
    const std::string target = request.params[1].get_str();
    // Only labels this wallet can actually settle against are accepted; a typo
    // in the counterparty chain would otherwise be recorded as a real swap.
    static const std::set<std::string> kTargetChains = {"BTC", "LTC", "DOGE"};
    if (kTargetChains.count(target) == 0) {
        throw JSONRPCError(RPC_INVALID_PARAMETER,
                           "target_chain must be one of BTC, LTC, DOGE (got \"" + target + "\")");
    }
    const std::vector<unsigned char> cpBytes = HexArg(request.params[2], "cp_pubkey");
    const CPubKey cpPub(cpBytes);
    if (!cpPub.IsValid() || cpPub.size() != 33) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "cp_pubkey must be a 33-byte compressed public key");
    }
    const CAmount satoshis = AmountFromValue(request.params[3]);
    if (satoshis <= 0) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "amount must be positive");
    }

    std::vector<unsigned char> secret;
    std::vector<unsigned char> secretHash;
    // A claimer must never mint the preimage: it learns the hash from the
    // counterparty and only later learns the secret, which is what makes the
    // reveal meaningful. Only the offer role generates a secret.
    if (role == "accept" || role == "claim") {
        if (request.params.size() < 5) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, role + " requires the counterparty secret_hash");
        }
        secretHash = HexArg(request.params[4], "secret_hash");
        if (secretHash.size() != 32) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "secret_hash must be 32 bytes (SHA-256)");
        }
    } else {
        secret.resize(32);
        GetStrongRandBytes(secret.data(), 32);
        unsigned char digest[32];
        CSHA256().Write(secret.data(), secret.size()).Finalize(digest);
        secretHash.assign(digest, digest + 32);
    }

    int64_t refundBlocks = DEFAULT_REFUND_BLOCKS;
    if (request.params.size() > 5) {
        const UniValue& v = request.params[5];
        if (v.isNum()) {
            refundBlocks = v.get_int64();
        } else if (v.isStr()) {
            // maza-cli may hand the value over as a JSON string.
            const std::string s = v.get_str();
            if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) {
                throw JSONRPCError(RPC_INVALID_PARAMETER, "refund_blocks must be a number");
            }
            refundBlocks = strtoll(s.c_str(), nullptr, 10);
        } else {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "refund_blocks must be a number");
        }
    }
    if (refundBlocks < 6) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "refund_blocks must be at least 6");
    }

    std::string ourAddress;
    const CPubKey ourKey = OurKey(pwallet, "swap-" + role, ourAddress);
    const bool weClaim = (role == "claim");
    const CPubKey claimPub = weClaim ? ourKey : cpPub;
    const CPubKey refundPub = weClaim ? cpPub : ourKey;

    const int64_t locktime = chainActive.Height() + refundBlocks;
    const CScript redeem = htlc::BuildRedeemScript(secretHash, claimPub, refundPub, locktime);
    const CScript escrowScript = htlc::P2SHScriptPubKey(redeem);

    // The wallet must know the redeem script or a refund could never be
    // signed, and must watch the escrow output or a funding payment is
    // invisible to it.
    if (!pwallet->AddCScript(redeem)) {
        throw JSONRPCError(RPC_WALLET_ERROR, "could not add the escrow redeem script to the wallet");
    }
    // CWallet redeclares AddWatchOnly as private; the CKeyStore interface it
    // implements is public, so reach it through the base. Best effort: the swap
    // record already tracks the outpoint, so watching is a convenience, not a
    // safety requirement.
    CKeyStore* keystore = pwallet;
    keystore->AddWatchOnly(escrowScript);

    SwapRecord rec;
    rec.id = SwapStore::NewId();
    rec.role = role;
    rec.status = "awaiting_funding";
    rec.target_chain = target;
    rec.secret_hash = HexStr(secretHash);
    rec.secret = secret.empty() ? std::string() : HexStr(secret);
    rec.cp_pubkey = HexStr(cpBytes);
    rec.claim_pubkey = HexStr(std::vector<unsigned char>(claimPub.begin(), claimPub.end()));
    rec.refund_pubkey = HexStr(std::vector<unsigned char>(refundPub.begin(), refundPub.end()));
    rec.our_branch = weClaim ? "claim" : "refund";
    rec.refund_address = weClaim ? std::string() : ourAddress;
    rec.redeem_hex = HexStr(redeem);
    rec.address = htlc::P2SHAddress(redeem);
    rec.amount = strprintf("%d.%08d", satoshis / COIN, satoshis % COIN);
    rec.satoshis = satoshis;
    rec.locktime = locktime;
    rec.created_ts = GetTime();
    rec.updated_ts = rec.created_ts;

    SwapStore& store = GetSwapStore();
    if (!store.Add(rec)) {
        throw JSONRPCError(RPC_WALLET_ERROR, "could not record the swap");
    }
    SaveStore(store);
    return rec.ToJSON();
}

UniValue swapfund(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() != 1) {
        throw std::runtime_error(
            "swapfund \"swap_id\"\n"
            "\nFund a swap escrow from this wallet and record the outpoint.\n"
            "\nArguments:\n"
            "1. \"swap_id\" (string, required) id returned by swapcreate\n"
            "\nResult: the updated swap record.\n"
            "\nExamples:\n"
            + HelpExampleCli("swapfund", "\"swp1a2b...\"")
            + HelpExampleRpc("swapfund", "\"swp1a2b...\"")
        );
    }

    SwapStore& store = GetSwapStore();
    SwapRecord& rec = RequireSwap(store, request.params[0].get_str());
    if (rec.role == "claim") {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "a claim-side escrow is funded by the counterparty");
    }
    if (rec.status != "awaiting_funding") {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "swap is " + rec.status + ", not awaiting_funding");
    }

    const CScript escrowScript = htlc::P2SHScriptPubKey(RedeemOf(rec));

    CWalletTx wtxNew;
    CReserveKey reservekey(pwallet);
    CAmount nFeeRequired = 0;
    int nChangePosRet = -1;
    std::string strError;
    std::vector<CRecipient> vecSend;
    CRecipient recipient = {escrowScript, static_cast<CAmount>(rec.satoshis), false};
    vecSend.push_back(recipient);
    CCoinControl coin_control;
    if (!pwallet->CreateTransaction(vecSend, wtxNew, reservekey, nFeeRequired, nChangePosRet, strError, coin_control)) {
        throw JSONRPCError(RPC_WALLET_ERROR, strError);
    }
    CValidationState state;
    if (!pwallet->CommitTransaction(wtxNew, reservekey, g_connman.get(), state)) {
        throw JSONRPCError(RPC_WALLET_ERROR, "rejected: " + state.GetRejectReason());
    }

    int vout = -1;
    for (size_t i = 0; i < wtxNew.tx->vout.size(); ++i) {
        if (wtxNew.tx->vout[i].scriptPubKey == escrowScript) {
            vout = static_cast<int>(i);
            break;
        }
    }
    if (vout < 0) {
        throw JSONRPCError(RPC_WALLET_ERROR, "funding transaction has no escrow output");
    }

    // CommitTransaction logs and swallows a mempool rejection and still returns
    // true, so confirm the funding actually landed before the record claims it.
    int64_t fundingHeight = 0;
    const CWalletTx* funding = pwallet->GetWalletTx(wtxNew.GetHash());
    const int depth = (funding != nullptr) ? funding->GetDepthInMainChain() : 0;
    if (!mempool.exists(wtxNew.GetHash()) && depth <= 0) {
        throw JSONRPCError(RPC_WALLET_ERROR,
                           "the funding transaction did not enter the mempool; the swap record is unchanged");
    }
    if (depth > 0 && funding != nullptr) {
        // Use the height the funding tx actually confirmed at, not the tip.
        const uint256& blockHash = funding->hashBlock;
        auto it = mapBlockIndex.find(blockHash);
        if (it != mapBlockIndex.end() && it->second != nullptr) {
            fundingHeight = it->second->nHeight;
        }
    }

    rec.funding_txid = wtxNew.GetHash().GetHex();
    rec.funding_vout = vout;
    rec.funding_height = fundingHeight;
    rec.status = "locked";
    rec.updated_ts = GetTime();
    store.Update(rec);
    SaveStore(store);
    return rec.ToJSON();
}

UniValue swapclaim(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() < 2 || request.params.size() > 3) {
        throw std::runtime_error(
            "swapclaim \"swap_id\" \"secret\" ( fee_sat )\n"
            "\nClaim an escrow whose claim branch this wallet holds, revealing the secret.\n"
            "\nArguments:\n"
            "1. \"swap_id\" (string, required) id returned by swapcreate\n"
            "2. \"secret\"  (string, required) the 32-byte preimage, hex\n"
            "3. fee_sat     (numeric, optional, default 20000) spend fee in satoshis\n"
            "\nResult: the updated swap record plus \"spend_txid\".\n"
            "\nExamples:\n"
            + HelpExampleCli("swapclaim", "\"swp1a2b...\" \"1076...\"")
            + HelpExampleRpc("swapclaim", "\"swp1a2b...\", \"1076...\"")
        );
    }

    SwapStore& store = GetSwapStore();
    SwapRecord& rec = RequireSwap(store, request.params[0].get_str());
    if (rec.our_branch != "claim") {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "this wallet does not hold the claim branch of that swap");
    }
    const std::vector<unsigned char> secret = HexArg(request.params[1], "secret");
    CAmount fee = DEFAULT_SWAP_FEE;
    if (request.params.size() == 3) {
        fee = AmountFromValue(request.params[2]);
        if (fee <= 0) throw JSONRPCError(RPC_INVALID_PARAMETER, "fee must be positive");
    }
    return SpendEscrow(pwallet, store, rec, true, secret, fee);
}

UniValue swaprefund(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() < 1 || request.params.size() > 2) {
        throw std::runtime_error(
            "swaprefund \"swap_id\" ( fee_sat )\n"
            "\nRefund an escrow this wallet funds, once the locktime height is reached.\n"
            "\nArguments:\n"
            "1. \"swap_id\" (string, required) id returned by swapcreate\n"
            "2. fee_sat     (numeric, optional, default 20000) spend fee in satoshis\n"
            "\nResult: the updated swap record plus \"spend_txid\".\n"
            "\nExamples:\n"
            + HelpExampleCli("swaprefund", "\"swp1a2b...\"")
            + HelpExampleRpc("swaprefund", "\"swp1a2b...\"")
        );
    }

    SwapStore& store = GetSwapStore();
    SwapRecord& rec = RequireSwap(store, request.params[0].get_str());
    if (rec.our_branch != "refund") {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "this wallet does not hold the refund branch of that swap");
    }
    CAmount fee = DEFAULT_SWAP_FEE;
    if (request.params.size() == 2) {
        fee = AmountFromValue(request.params[1]);
        if (fee <= 0) throw JSONRPCError(RPC_INVALID_PARAMETER, "fee must be positive");
    }
    return SpendEscrow(pwallet, store, rec, false, std::vector<unsigned char>(), fee);
}

UniValue swapadoptfunding(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() != 3) {
        throw std::runtime_error(
            "swapadoptfunding \"swap_id\" \"txid\" vout\n"
            "\nRecord an escrow that was funded by the counterparty, so a claim-side\n"
            "swap can be claimed. The output must pay this swap's escrow script.\n"
            "\nArguments:\n"
            "1. \"swap_id\" (string, required) id returned by swapcreate\n"
            "2. \"txid\"    (string, required) transaction that paid the escrow\n"
            "3. vout         (numeric, required) escrow output index\n"
            "\nResult: the updated swap record.\n"
            "\nExamples:\n"
            + HelpExampleCli("swapadoptfunding", "\"swp1a2b...\" \"9f8e...\" 0")
            + HelpExampleRpc("swapadoptfunding", "\"swp1a2b...\", \"9f8e...\", 0")
        );
    }

    SwapStore& store = GetSwapStore();
    SwapRecord& rec = RequireSwap(store, request.params[0].get_str());
    if (rec.role != "claim") {
        // offer/accept escrows are funded by this wallet through swapfund, which
        // creates the transaction and knows its inputs; adoption is only for the
        // claim side, where the counterparty pays.
        throw JSONRPCError(RPC_INVALID_PARAMETER,
                           "swapadoptfunding is for claim-side swaps; use swapfund for " + rec.role);
    }
    if (rec.status != "awaiting_funding") {
        throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "swap is " + rec.status + ", not awaiting_funding");
    }
    const std::string txid = request.params[1].get_str();
    if (!IsHex(txid) || txid.size() != 64) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "txid must be 32 bytes of hex");
    }

    int64_t vout = -1;
    if (request.params[2].isNum()) {
        vout = request.params[2].get_int64();
    } else if (request.params[2].isStr()) {
        const std::string s = request.params[2].get_str();
        if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "vout must be a number");
        }
        vout = strtoll(s.c_str(), nullptr, 10);
    } else {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "vout must be a number");
    }

    CTransactionRef tx;
    uint256 hashBlock;
    if (!GetTransaction(uint256S(txid), tx, Params().GetConsensus(), hashBlock, true)) {
        // The counterparty may fund and tell us before it confirms, so fall back
        // to the mempool before giving up.
        tx = mempool.get(uint256S(txid));
        if (!tx) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "no such transaction: " + txid);
        }
    }
    if (vout < 0 || static_cast<size_t>(vout) >= tx->vout.size()) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "vout is out of range for that transaction");
    }

    const CScript escrowScript = htlc::P2SHScriptPubKey(RedeemOf(rec));
    if (tx->vout[vout].scriptPubKey != escrowScript) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "that output does not pay this swap's escrow script");
    }

    const COutPoint outpoint(uint256S(txid), static_cast<uint32_t>(vout));
    if (!hashBlock.IsNull()) {
        Coin coin;
        if (!pcoinsTip->GetCoin(outpoint, coin) || coin.IsSpent()) {
            throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "escrow output is already spent");
        }
    } else {
        // Unconfirmed: the coin is not in the UTXO set yet, so look for a
        // mempool transaction that already spends this outpoint instead.
        LOCK(mempool.cs);
        for (const auto& entry : mempool.mapTx) {
            for (const CTxIn& in : entry.GetTx().vin) {
                if (in.prevout == outpoint) {
                    throw JSONRPCError(RPC_INVALID_ADDRESS_OR_KEY, "escrow output is already being spent");
                }
            }
        }
    }
    if (tx->vout[vout].nValue < rec.satoshis) {
        throw JSONRPCError(RPC_INVALID_PARAMETER,
                           strprintf("escrow holds %d satoshis, less than the agreed %d",
                                     tx->vout[vout].nValue, rec.satoshis));
    }

    // Trust the chain over our own bookkeeping for the escrowed amount.
    rec.satoshis = tx->vout[vout].nValue;
    rec.funding_txid = txid;
    rec.funding_vout = vout;
    // The funding block's own height, not the current tip: adoption can happen
    // long after the funding confirmed.
    int64_t adoptedHeight = 0;
    if (!hashBlock.IsNull()) {
        auto it = mapBlockIndex.find(hashBlock);
        if (it != mapBlockIndex.end() && it->second != nullptr) {
            adoptedHeight = it->second->nHeight;
        }
    }
    rec.funding_height = adoptedHeight;
    rec.status = "locked";
    rec.updated_ts = GetTime();
    store.Update(rec);
    SaveStore(store);
    return rec.ToJSON();
}

UniValue swapget(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() != 1) {
        throw std::runtime_error(
            "swapget \"swap_id\"\n"
            "\nReturn one swap record. funding_height is the block the funding transaction\n"
            "confirmed in, or 0 while that transaction is still unconfirmed — it is not a\n"
            "claim that the escrow sits in block zero.\n"
            "\nArguments:\n"
            "1. \"swap_id\" (string, required)\n"
            "\nResult: the swap record.\n"
        );
    }
    SwapStore& store = GetSwapStore();
    return RequireSwap(store, request.params[0].get_str()).ToJSON();
}

UniValue swaplist(const JSONRPCRequest& request)
{
    CWallet* pwallet = GetWalletForJSONRPCRequest(request);
    if (!EnsureWalletIsAvailable(pwallet, request.fHelp)) return NullUniValue;
    if (request.fHelp || request.params.size() > 1) {
        throw std::runtime_error(
            "swaplist ( \"status\" )\n"
            "\nList swap records known to this wallet.\n"
            "\nArguments:\n"
            "1. \"status\" (string, optional) only return swaps in this status\n"
            "\nResult: an array of swap records.\n"
        );
    }

    std::string filter;
    if (request.params.size() == 1) {
        if (!request.params[0].isStr()) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "status must be a string");
        }
        filter = request.params[0].get_str();
    }

    UniValue out(UniValue::VARR);
    for (const SwapRecord& rec : GetSwapStore().List()) {
        if (!filter.empty() && rec.status != filter) continue;
        out.push_back(rec.ToJSON());
    }
    return out;
}

static const CRPCCommand commands[] =
{ //  category              name                      actor (function)         argNames
  //  --------------------- ------------------------  -----------------------  ----------
    { "swap",               "swapcreate",             &swapcreate,             {"role", "target_chain", "cp_pubkey", "amount", "secret_hash", "refund_blocks"} },
    { "swap",               "swapfund",               &swapfund,               {"swap_id"} },
    { "swap",               "swapadoptfunding",       &swapadoptfunding,       {"swap_id", "txid", "vout"} },
    { "swap",               "swapclaim",              &swapclaim,              {"swap_id", "secret", "fee_sat"} },
    { "swap",               "swaprefund",             &swaprefund,             {"swap_id", "fee_sat"} },
    { "swap",               "swapget",                &swapget,                {"swap_id"} },
    { "swap",               "swaplist",               &swaplist,               {"status"} },
};

void RegisterSwapWalletRPCCommands(CRPCTable &t)
{
    for (unsigned int vcidx = 0; vcidx < ARRAYLEN(commands); vcidx++)
        t.appendCommand(commands[vcidx].name, &commands[vcidx]);
}
