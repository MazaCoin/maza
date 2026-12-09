// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// Atomic-swap HTLC RPC commands.
//
// These are pure script/address helpers: they never touch wallet keys, never
// sign, and never broadcast. The node only computes what an escrow looks like
// and inspects spends; claiming and refunding stays in the wallet that holds
// the key. That keeps the node usable as a swap coordinator without becoming a
// custodian.
//
// The P2SH address is derived with this chain's base58 prefix from
// chainparams, so it is a MAZA address (version byte 9), not a Bitcoin one.

#include "rpc/server.h"

#include "chainparams.h"
#include "swap/htlc.h"
#include "util.h"
#include "utilstrencodings.h"

#include <univalue.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace {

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

CScript ScriptArg(const UniValue& value, const std::string& name)
{
    const std::vector<unsigned char> raw = HexArg(value, name);
    return CScript(raw.begin(), raw.end());
}

int64_t LocktimeArg(const UniValue& value)
{
    int64_t locktime = 0;
    if (value.isNum()) {
        locktime = value.get_int64();
    } else if (value.isStr()) {
        // maza-cli hands parameters over as JSON strings for commands that have
        // no entry in the RPC conversion table.
        const std::string s = value.get_str();
        if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) {
            throw JSONRPCError(RPC_INVALID_PARAMETER, "locktime must be a block height");
        }
        locktime = strtoll(s.c_str(), nullptr, 10);
    } else {
        throw JSONRPCError(RPC_INVALID_PARAMETER, "locktime must be a block height");
    }
    return locktime;
}

// htlc:: throws std::invalid_argument for malformed escrow parameters; surface
// those as RPC parameter errors instead of a generic 500.
template <typename Fn>
UniValue Guarded(Fn fn)
{
    try {
        return fn();
    } catch (const std::invalid_argument& e) {
        throw JSONRPCError(RPC_INVALID_PARAMETER, e.what());
    }
}

} // anonymous namespace

UniValue swapredeemscript(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 4) {
        throw std::runtime_error(
            "swapredeemscript \"secret_hash\" \"claim_pubkey\" \"refund_pubkey\" locktime\n"
            "\nBuild a MAZA atomic-swap HTLC escrow and return its script, address and scriptPubKey.\n"
            "\nArguments:\n"
            "1. \"secret_hash\"   (string, required) 32-byte SHA-256 of the swap secret, hex\n"
            "2. \"claim_pubkey\"  (string, required) 33-byte compressed public key that may claim with the secret, hex\n"
            "3. \"refund_pubkey\" (string, required) 33-byte compressed public key that may refund after the locktime, hex\n"
            "4. locktime         (numeric, required) block height at which the refund branch becomes spendable\n"
            "\nResult:\n"
            "{\n"
            "  \"redeem_script\" : \"hex\",   (string) the escrow redeem script\n"
            "  \"p2sh_address\"  : \"addr\",  (string) the MAZA P2SH address of the escrow\n"
            "  \"script_pubkey\" : \"hex\",   (string) the P2SH scriptPubKey to fund\n"
            "  \"locktime\"      : n         (numeric) refund height\n"
            "}\n"
            "\nExamples:\n"
            + HelpExampleCli("swapredeemscript", "\"6c60f404f8167a38fc70eaf8aa17ac351023bef86bcb9d1086a19afe95bd5333\" \"02aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\" \"03bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\" 900000")
            + HelpExampleRpc("swapredeemscript", "\"6c60f404...\", \"02aa...\", \"03bb...\", 900000")
        );
    }

    return Guarded([&]() {
        const std::vector<unsigned char> secretHash = HexArg(request.params[0], "secret_hash");
        const std::vector<unsigned char> claimBytes = HexArg(request.params[1], "claim_pubkey");
        const std::vector<unsigned char> refundBytes = HexArg(request.params[2], "refund_pubkey");
        const int64_t locktime = LocktimeArg(request.params[3]);

        const CScript redeem = htlc::BuildRedeemScript(secretHash, CPubKey(claimBytes), CPubKey(refundBytes), locktime);

        UniValue result(UniValue::VOBJ);
        result.pushKV("redeem_script", HexStr(redeem));
        result.pushKV("p2sh_address", htlc::P2SHAddress(redeem));
        result.pushKV("script_pubkey", HexStr(htlc::P2SHScriptPubKey(redeem)));
        result.pushKV("locktime", locktime);
        return result;
    });
}

UniValue swapaddress(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1) {
        throw std::runtime_error(
            "swapaddress \"redeem_script\"\n"
            "\nReturn the MAZA P2SH address of an escrow redeem script.\n"
            "\nArguments:\n"
            "1. \"redeem_script\" (string, required) the escrow redeem script, hex\n"
            "\nResult:\n"
            "\"address\" (string) the P2SH address to fund\n"
            "\nExamples:\n"
            + HelpExampleCli("swapaddress", "\"63a820...\"")
            + HelpExampleRpc("swapaddress", "\"63a820...\"")
        );
    }

    return Guarded([&]() {
        const CScript redeem = ScriptArg(request.params[0], "redeem_script");
        return UniValue(htlc::P2SHAddress(redeem));
    });
}

UniValue swapscriptpubkey(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 1) {
        throw std::runtime_error(
            "swapscriptpubkey \"redeem_script\"\n"
            "\nReturn the P2SH scriptPubKey of an escrow redeem script.\n"
            "\nArguments:\n"
            "1. \"redeem_script\" (string, required) the escrow redeem script, hex\n"
            "\nResult:\n"
            "\"scriptpubkey\" (string) OP_HASH160 <20-byte id> OP_EQUAL, hex\n"
            "\nExamples:\n"
            + HelpExampleCli("swapscriptpubkey", "\"63a820...\"")
            + HelpExampleRpc("swapscriptpubkey", "\"63a820...\"")
        );
    }

    return Guarded([&]() {
        const CScript redeem = ScriptArg(request.params[0], "redeem_script");
        return UniValue(HexStr(htlc::P2SHScriptPubKey(redeem)));
    });
}

UniValue swapclaimscriptsig(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 3) {
        throw std::runtime_error(
            "swapclaimscriptsig \"signature\" \"secret\" \"redeem_script\"\n"
            "\nAssemble the scriptSig that claims an escrow by revealing the secret.\n"
            "The signature must already have been produced by the claim key holder.\n"
            "\nArguments:\n"
            "1. \"signature\"     (string, required) DER signature over the claim transaction, hex\n"
            "2. \"secret\"        (string, required) the 32-byte swap secret, hex\n"
            "3. \"redeem_script\" (string, required) the escrow redeem script, hex\n"
            "\nResult:\n"
            "\"scriptsig\" (string) OP_1 <sig> <secret> <redeemScript>, hex\n"
            "\nExamples:\n"
            + HelpExampleCli("swapclaimscriptsig", "\"3045...\" \"1076...\" \"63a820...\"")
            + HelpExampleRpc("swapclaimscriptsig", "\"3045...\", \"1076...\", \"63a820...\"")
        );
    }

    return Guarded([&]() {
        const std::vector<unsigned char> sig = HexArg(request.params[0], "signature");
        const std::vector<unsigned char> secret = HexArg(request.params[1], "secret");
        const CScript redeem = ScriptArg(request.params[2], "redeem_script");
        return UniValue(HexStr(htlc::ClaimScriptSig(sig, secret, redeem)));
    });
}

UniValue swaprefundscriptsig(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 2) {
        throw std::runtime_error(
            "swaprefundscriptsig \"signature\" \"redeem_script\"\n"
            "\nAssemble the scriptSig that refunds an escrow. It is only valid once the\n"
            "chain height reaches the escrow locktime.\n"
            "\nArguments:\n"
            "1. \"signature\"     (string, required) DER signature over the refund transaction, hex\n"
            "2. \"redeem_script\" (string, required) the escrow redeem script, hex\n"
            "\nResult:\n"
            "\"scriptsig\" (string) OP_0 <sig> <redeemScript>, hex\n"
            "\nExamples:\n"
            + HelpExampleCli("swaprefundscriptsig", "\"3045...\" \"63a820...\"")
            + HelpExampleRpc("swaprefundscriptsig", "\"3045...\", \"63a820...\"")
        );
    }

    return Guarded([&]() {
        const std::vector<unsigned char> sig = HexArg(request.params[0], "signature");
        const CScript redeem = ScriptArg(request.params[1], "redeem_script");
        return UniValue(HexStr(htlc::RefundScriptSig(sig, redeem)));
    });
}

UniValue swapextractsecret(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 2) {
        throw std::runtime_error(
            "swapextractsecret \"script_sig\" \"secret_hash\"\n"
            "\nRecover the swap secret from a claim spend. This is how a counterparty\n"
            "learns the preimage after an escrow is claimed on-chain.\n"
            "\nArguments:\n"
            "1. \"script_sig\"   (string, required) the spending scriptSig, hex\n"
            "2. \"secret_hash\"  (string, required) the 32-byte SHA-256 the secret must hash to, hex\n"
            "\nResult:\n"
            "{\n"
            "  \"isclaim\" : true|false,  (boolean) whether this spend takes the claim branch\n"
            "  \"secret\"  : \"hex\"       (string, only when isclaim) the revealed preimage\n"
            "}\n"
            "\nExamples:\n"
            + HelpExampleCli("swapextractsecret", "\"5145...\" \"6c60f404...\"")
            + HelpExampleRpc("swapextractsecret", "\"5145...\", \"6c60f404...\"")
        );
    }

    return Guarded([&]() {
        const CScript scriptSig = ScriptArg(request.params[0], "script_sig");
        const std::vector<unsigned char> secretHash = HexArg(request.params[1], "secret_hash");

        std::vector<unsigned char> secret;
        const bool isClaim = htlc::ExtractClaimSecret(scriptSig, secretHash, secret);

        UniValue result(UniValue::VOBJ);
        result.pushKV("isclaim", isClaim);
        if (isClaim) {
            result.pushKV("secret", HexStr(secret));
        }
        return result;
    });
}

UniValue swapisrefund(const JSONRPCRequest& request)
{
    if (request.fHelp || request.params.size() != 2) {
        throw std::runtime_error(
            "swapisrefund \"script_sig\" \"redeem_script\"\n"
            "\nReport whether a spend takes the refund branch of the given escrow.\n"
            "\nArguments:\n"
            "1. \"script_sig\"     (string, required) the spending scriptSig, hex\n"
            "2. \"redeem_script\"  (string, required) the escrow redeem script, hex\n"
            "\nResult:\n"
            "true|false (boolean)\n"
            "\nExamples:\n"
            + HelpExampleCli("swapisrefund", "\"0045...\" \"63a820...\"")
            + HelpExampleRpc("swapisrefund", "\"0045...\", \"63a820...\"")
        );
    }

    return Guarded([&]() {
        const CScript scriptSig = ScriptArg(request.params[0], "script_sig");
        const CScript redeem = ScriptArg(request.params[1], "redeem_script");
        return UniValue(htlc::IsRefundSpend(scriptSig, redeem));
    });
}

static const CRPCCommand commands[] =
{ //  category              name                      actor (function)         argNames
  //  --------------------- ------------------------  -----------------------  ----------
    { "swap",               "swapredeemscript",       &swapredeemscript,       {"secret_hash", "claim_pubkey", "refund_pubkey", "locktime"} },
    { "swap",               "swapaddress",            &swapaddress,            {"redeem_script"} },
    { "swap",               "swapscriptpubkey",       &swapscriptpubkey,       {"redeem_script"} },
    { "swap",               "swapclaimscriptsig",     &swapclaimscriptsig,     {"signature", "secret", "redeem_script"} },
    { "swap",               "swaprefundscriptsig",    &swaprefundscriptsig,    {"signature", "redeem_script"} },
    { "swap",               "swapextractsecret",      &swapextractsecret,      {"script_sig", "secret_hash"} },
    { "swap",               "swapisrefund",           &swapisrefund,           {"script_sig", "redeem_script"} },
};

void RegisterSwapRPCCommands(CRPCTable &t)
{
    for (unsigned int vcidx = 0; vcidx < ARRAYLEN(commands); vcidx++)
        t.appendCommand(commands[vcidx].name, &commands[vcidx]);
}
