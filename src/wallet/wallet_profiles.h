// Copyright (c) 2024 The MazaCoin developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WALLET_WALLET_PROFILES_H
#define BITCOIN_WALLET_WALLET_PROFILES_H

#include <serialize.h>
#include <string>

/** Wallet derivation profile */
enum class WalletProfile : uint8_t {
    LEGACY_HD   = 0,  // m/0'/0'/i' (existing Maza HD)
    BIP39_BIP44 = 1,  // m/44'/13'/0'/change/i (BIP39+BIP44 standard)
};

inline std::string WalletProfileToString(WalletProfile p) {
    switch (p) {
        case WalletProfile::LEGACY_HD:   return "legacy_hd";
        case WalletProfile::BIP39_BIP44: return "bip39_bip44";
        default:                         return "unknown";
    }
}

inline WalletProfile WalletProfileFromString(const std::string& s) {
    if (s == "bip39_bip44") return WalletProfile::BIP39_BIP44;
    return WalletProfile::LEGACY_HD;
}

#endif // BITCOIN_WALLET_WALLET_PROFILES_H
