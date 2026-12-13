// Copyright (c) 2024 The MazaCoin developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>
#include <wallet/bip39.h>
#include <utilstrencodings.h>

BOOST_AUTO_TEST_SUITE(bip39_tests)

// BIP39 test vector: 128-bit entropy, no passphrase
// Entropy: 00000000000000000000000000000000
// Mnemonic: abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about
// Seed (no passphrase): 5eb00bbddcf069084889a8ab9155568165f5c453ccb85e70811aaed6f6da5fc19a5ac40b389cd370d086206dec8aa6c43daea6690f20ad3d8d48b2d2ce9e38e4
BOOST_AUTO_TEST_CASE(bip39_vector_all_zeros)
{
    std::string mnemonic = "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about";
    BOOST_CHECK(bip39::ValidateMnemonic(mnemonic));

    std::vector<unsigned char> seed = bip39::MnemonicToSeed(mnemonic, "");
    BOOST_CHECK_EQUAL(seed.size(), 64U);

    std::string seed_hex = HexStr(seed.begin(), seed.end());
    BOOST_CHECK_EQUAL(seed_hex, "5eb00bbddcf069084889a8ab9155568165f5c453ccb85e70811aaed6f6da5fc19a5ac40b389cd370d086206dec8aa6c43daea6690f20ad3d8d48b2d2ce9e38e4");
}

// BIP39 test vector: 128-bit entropy, passphrase "TREZOR"
// Mnemonic: abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about
// Seed (passphrase TREZOR): c55257c360c07c72029aebc1b53c05ed0362ada38ead3e3e7e24990e765695250b498110d5ee499834cee0c0a2f30cd1d87e93851614dd3d5fae9be93dfe2ec3
BOOST_AUTO_TEST_CASE(bip39_vector_with_passphrase)
{
    std::string mnemonic = "abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon about";
    std::vector<unsigned char> seed = bip39::MnemonicToSeed(mnemonic, "TREZOR");
    BOOST_CHECK_EQUAL(seed.size(), 64U);

    std::string seed_hex = HexStr(seed.begin(), seed.end());
    BOOST_CHECK_EQUAL(seed_hex, "c55257c360c07c72029aebc1b53c05ed0362ada38ead3e3e7e24990e765695250b498110d5ee499834cee0c0a2f30cd1d87e93851614dd3d5fae9be93dfe2ec3");
}

// BIP39 test vector: 256-bit entropy
// Entropy: ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff
// Mnemonic: zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo wrong
BOOST_AUTO_TEST_CASE(bip39_vector_all_ones)
{
    std::string mnemonic = "zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo wrong";
    // This is actually invalid - 24 words of "zoo" + "wrong" doesn't have valid checksum
    // Correct vector: zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo vote
    std::string correct_mnemonic = "zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo zoo vote";
    BOOST_CHECK(bip39::ValidateMnemonic(correct_mnemonic));
}

// Test mnemonic generation produces valid mnemonics
BOOST_AUTO_TEST_CASE(bip39_generate_and_validate)
{
    // Generate 12-word mnemonic
    std::string m12 = bip39::GenerateMnemonic(128);
    BOOST_CHECK(!m12.empty());
    BOOST_CHECK(bip39::ValidateMnemonic(m12));

    // Count words
    int word_count = 1;
    for (char c : m12) if (c == ' ') word_count++;
    BOOST_CHECK_EQUAL(word_count, 12);

    // Generate 24-word mnemonic
    std::string m24 = bip39::GenerateMnemonic(256);
    BOOST_CHECK(!m24.empty());
    BOOST_CHECK(bip39::ValidateMnemonic(m24));

    word_count = 1;
    for (char c : m24) if (c == ' ') word_count++;
    BOOST_CHECK_EQUAL(word_count, 24);
}

// Test invalid mnemonics are rejected
BOOST_AUTO_TEST_CASE(bip39_invalid_mnemonics)
{
    // Wrong word count
    BOOST_CHECK(!bip39::ValidateMnemonic("abandon abandon abandon"));

    // Invalid word
    BOOST_CHECK(!bip39::ValidateMnemonic("abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon notaword"));

    // Bad checksum (change last word)
    BOOST_CHECK(!bip39::ValidateMnemonic("abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon abandon"));
}

// Test wordlist size
BOOST_AUTO_TEST_CASE(bip39_wordlist_size)
{
    const auto& wl = bip39::GetWordlist();
    BOOST_CHECK_EQUAL(wl.size(), 2048U);
    BOOST_CHECK_EQUAL(wl[0], "abandon");
    BOOST_CHECK_EQUAL(wl[2047], "zoo");
}

BOOST_AUTO_TEST_SUITE_END()
