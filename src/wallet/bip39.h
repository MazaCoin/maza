// Copyright (c) 2024 The MazaCoin developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WALLET_BIP39_H
#define BITCOIN_WALLET_BIP39_H

#include <stdint.h>
#include <string>
#include <vector>

namespace bip39 {

static const size_t WORDLIST_SIZE = 2048;

/** Generate a BIP39 mnemonic phrase.
 * @param strength_bits 128 for 12 words, 256 for 24 words
 * @return space-separated mnemonic words, empty on error
 */
std::string GenerateMnemonic(int strength_bits = 128);

/** Validate a BIP39 mnemonic phrase (checksum + wordlist membership). */
bool ValidateMnemonic(const std::string& mnemonic);

/** Convert mnemonic + optional passphrase to 64-byte seed via PBKDF2-HMAC-SHA512. */
std::vector<unsigned char> MnemonicToSeed(const std::string& mnemonic,
                                          const std::string& passphrase = "");

/** Get the English wordlist (2048 entries). */
const std::vector<std::string>& GetWordlist();

} // namespace bip39

#endif // BITCOIN_WALLET_BIP39_H
