// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "wallet/swapstore.h"

#include "random.h"
#include "tinyformat.h"

#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace {

UniValue Num(int64_t v)
{
    return UniValue(UniValue::VNUM, strprintf("%lld", static_cast<long long>(v)));
}

int64_t Num(const UniValue& v)
{
    if (v.isNum()) return v.get_int64();
    if (v.isStr()) return strtoll(v.get_str().c_str(), nullptr, 10);
    return 0;
}

std::string Str(const UniValue& v)
{
    if (v.isStr()) return v.get_str();
    if (v.isNum()) return v.getValStr();
    return std::string();
}

} // anonymous namespace

UniValue SwapRecord::ToJSON() const
{
    UniValue o(UniValue::VOBJ);
    o.pushKV("id", id);
    o.pushKV("role", role);
    o.pushKV("status", status);
    o.pushKV("target_chain", target_chain);
    o.pushKV("secret_hash", secret_hash);
    o.pushKV("secret", secret);
    o.pushKV("cp_pubkey", cp_pubkey);
    o.pushKV("claim_pubkey", claim_pubkey);
    o.pushKV("our_branch", our_branch);
    o.pushKV("refund_pubkey", refund_pubkey);
    o.pushKV("refund_address", refund_address);
    o.pushKV("redeem_hex", redeem_hex);
    o.pushKV("address", address);
    o.pushKV("amount", amount);
    o.pushKV("satoshis", Num(satoshis));
    o.pushKV("locktime", Num(locktime));
    o.pushKV("funding_txid", funding_txid);
    o.pushKV("funding_vout", Num(funding_vout));
    o.pushKV("funding_height", Num(funding_height));
    o.pushKV("created_ts", Num(created_ts));
    o.pushKV("updated_ts", Num(updated_ts));
    return o;
}

SwapRecord SwapRecord::FromJSON(const UniValue& v)
{
    SwapRecord r;
    if (!v.isObject()) return r;
    r.id = Str(v["id"]);
    r.role = Str(v["role"]);
    r.status = Str(v["status"]);
    r.target_chain = Str(v["target_chain"]);
    r.secret_hash = Str(v["secret_hash"]);
    r.secret = Str(v["secret"]);
    r.cp_pubkey = Str(v["cp_pubkey"]);
    r.claim_pubkey = Str(v["claim_pubkey"]);
    r.our_branch = Str(v["our_branch"]);
    r.refund_pubkey = Str(v["refund_pubkey"]);
    r.refund_address = Str(v["refund_address"]);
    r.redeem_hex = Str(v["redeem_hex"]);
    r.address = Str(v["address"]);
    r.amount = Str(v["amount"]);
    r.satoshis = Num(v["satoshis"]);
    r.locktime = Num(v["locktime"]);
    r.funding_txid = Str(v["funding_txid"]);
    r.funding_vout = Num(v["funding_vout"]);
    r.funding_height = Num(v["funding_height"]);
    r.created_ts = Num(v["created_ts"]);
    r.updated_ts = Num(v["updated_ts"]);
    return r;
}

SwapStore::SwapStore(std::string path) : m_path(std::move(path)) {}

std::string SwapStore::NewId()
{
    return "swp" + GetRandHash().GetHex().substr(0, 24);
}

SwapRecord* SwapStore::Find(const std::string& id)
{
    for (SwapRecord& r : m_records) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

SwapRecord* SwapStore::Get(const std::string& id)
{
    LOCK(cs_swaprecords);
    return Find(id);
}

std::vector<SwapRecord> SwapStore::List() const
{
    LOCK(cs_swaprecords);
    return m_records;
}

bool SwapStore::Add(const SwapRecord& rec)
{
    LOCK(cs_swaprecords);
    if (Find(rec.id) != nullptr) return false;
    m_records.push_back(rec);
    return true;
}

bool SwapStore::Update(const SwapRecord& rec)
{
    LOCK(cs_swaprecords);
    SwapRecord* existing = Find(rec.id);
    if (existing == nullptr) return false;
    *existing = rec;
    return true;
}

bool SwapStore::Load()
{
    LOCK(cs_swaprecords);
    m_records.clear();
    std::ifstream in(m_path);
    if (!in.good()) return true;  // no file yet is not an error
    std::stringstream ss;
    ss << in.rdbuf();
    UniValue v;
    if (!v.read(ss.str().c_str())) return false;
    if (!v.isArray()) return false;
    for (const UniValue& item : v.getValues()) {
        SwapRecord r = SwapRecord::FromJSON(item);
        if (!r.id.empty()) m_records.push_back(r);
    }
    return true;
}

bool SwapStore::Save() const
{
    LOCK(cs_swaprecords);
    UniValue arr(UniValue::VARR);
    for (const SwapRecord& r : m_records) {
        arr.push_back(r.ToJSON());
    }

    const std::string tmp = m_path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::out | std::ios::trunc);
        if (!out.good()) return false;
        out << arr.write(2) << "\n";
        out.flush();
        if (!out.good()) {
            std::remove(tmp.c_str());
            return false;
        }
    }
    // Rename is atomic on POSIX: a reader sees either the old file or the new
    // one, never a truncated mix of both.
    if (std::rename(tmp.c_str(), m_path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}
