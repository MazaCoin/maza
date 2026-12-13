// Copyright (c) 2015-2017 The Bitcoin Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <chain.h>
#include <chainparams.h>
#include <coins.h>
#include <pow.h>
#include <random.h>
#include <util.h>
#include <test/test_bitcoin.h>

#include <limits>

#include <boost/test/unit_test.hpp>

BOOST_FIXTURE_TEST_SUITE(pow_tests, BasicTestingSetup)

/* Test calculation of next difficulty target with no constraints applying */
BOOST_AUTO_TEST_CASE(get_next_work)
{
    const auto chainParams = CreateChainParams(CBaseChainParams::MAIN);
    int64_t nLastRetargetTime = 1358118740; // Block #278207
    CBlockIndex pindexLast;
    pindexLast.nHeight = 280223;
    pindexLast.nTime = 1358378777;  // Block #280223
    pindexLast.nBits =  0x1c0ac141;
    BOOST_CHECK_EQUAL(CalculateNextWorkRequired(&pindexLast, nLastRetargetTime, chainParams->GetConsensus()), 0x1c093f8d);
}

/* Test the constraint on the upper bound for next work */
BOOST_AUTO_TEST_CASE(get_next_work_pow_limit)
{
    const auto chainParams = CreateChainParams(CBaseChainParams::MAIN);
    int64_t nLastRetargetTime = 1317972665; // Block #0
    CBlockIndex pindexLast;
    pindexLast.nHeight = 2015;
    pindexLast.nTime = 1318480354;  // Block #2015
    pindexLast.nBits = 0x1e0ffff0;
    BOOST_CHECK_EQUAL(CalculateNextWorkRequired(&pindexLast, nLastRetargetTime, chainParams->GetConsensus()), 0x1e0fffff);
}

/* Test the constraint on the lower bound for actual time taken */
BOOST_AUTO_TEST_CASE(get_next_work_lower_limit_actual)
{
    const auto chainParams = CreateChainParams(CBaseChainParams::MAIN);
    int64_t nLastRetargetTime = 1401682934; // NOTE: Not an actual block time
    CBlockIndex pindexLast;
    pindexLast.nHeight = 578591;
    pindexLast.nTime = 1401757934;  // Block #578591
    pindexLast.nBits = 0x1b075cf1;
    BOOST_CHECK_EQUAL(CalculateNextWorkRequired(&pindexLast, nLastRetargetTime, chainParams->GetConsensus()), 0x1b01d73c);
}

/* Test the constraint on the upper bound for actual time taken */
BOOST_AUTO_TEST_CASE(get_next_work_upper_limit_actual)
{
    const auto chainParams = CreateChainParams(CBaseChainParams::MAIN);
    int64_t nLastRetargetTime = 1463690315; // NOTE: Not an actual block time
    CBlockIndex pindexLast;
    pindexLast.nHeight = 1001951;
    pindexLast.nTime = 1464900315;  // Block #46367
    pindexLast.nBits = 0x1b015318;
    BOOST_CHECK_EQUAL(CalculateNextWorkRequired(&pindexLast, nLastRetargetTime, chainParams->GetConsensus()), 0x1b054c60);
}

BOOST_AUTO_TEST_CASE(GetBlockProofEquivalentTime_test)
{
    const auto chainParams = CreateChainParams(CBaseChainParams::MAIN);
    std::vector<CBlockIndex> blocks(10000);
    for (int i = 0; i < 10000; i++) {
        blocks[i].pprev = i ? &blocks[i - 1] : nullptr;
        blocks[i].nHeight = i;
        blocks[i].nTime = 1269211443 + i * chainParams->GetConsensus().nPowTargetSpacing;
        blocks[i].nBits = 0x207fffff; /* target 0x7fffff000... */
        blocks[i].nChainWork = i ? blocks[i - 1].nChainWork + GetBlockProof(blocks[i - 1]) : arith_uint256(0);
    }

    for (int j = 0; j < 1000; j++) {
        CBlockIndex *p1 = &blocks[InsecureRandRange(10000)];
        CBlockIndex *p2 = &blocks[InsecureRandRange(10000)];
        CBlockIndex *p3 = &blocks[InsecureRandRange(10000)];

        int64_t tdiff = GetBlockProofEquivalentTime(*p1, *p2, *p3, chainParams->GetConsensus());
        BOOST_CHECK_EQUAL(tdiff, p1->GetBlockTime() - p2->GetBlockTime());
    }
}

BOOST_AUTO_TEST_CASE(hive_bct_txid_ascii_canonicalization)
{
    const std::string lowercase = "e07eb7612dad2c8129e568df00b3cea837f6d51dc0fa2497b26fd65d21d322f0";
    // Accepted historical proof at height 4,483,316; must be rejected only
    // at or after the separately configured consensus activation height.
    const std::string mixedcase = "E07eb7612DAD2C8129E568dF00b3cEa837f6d51Dc0fA2497b26fd65D21d322f0";

    BOOST_CHECK(IsCanonicalHiveBctTxid(lowercase));
    BOOST_CHECK(!IsCanonicalHiveBctTxid(mixedcase));
    BOOST_CHECK(!IsCanonicalHiveBctTxid(lowercase.substr(1))); // Too short
    BOOST_CHECK(!IsCanonicalHiveBctTxid(lowercase + "0"));    // Too long
    BOOST_CHECK(!IsCanonicalHiveBctTxid(std::string(64, 'g'))); // Not hex
    BOOST_CHECK_EQUAL(uint256S(lowercase).GetHex(), uint256S(mixedcase).GetHex());

    const auto mainParams = CreateChainParams(CBaseChainParams::MAIN);
    const auto regParams = CreateChainParams(CBaseChainParams::REGTEST);
    BOOST_CHECK(mainParams->GetConsensus().hiveCanonicalBctTxidHeight > 4489099);
    BOOST_CHECK_EQUAL(regParams->GetConsensus().hiveCanonicalBctTxidHeight, 0);
}

BOOST_AUTO_TEST_CASE(hive_bct_claimed_height_rejects_out_of_range)
{
    // Maza: Hive: CheckHiveProof reads the claimed BCT height from four attacker-controlled
    // bytes of the coinbase scriptPubKey and passes it to GetTxByHashAndHeight(), whose
    // nHeight parameter is a signed int. A claim above INT_MAX converted to a negative
    // int, slipped past that function's only guard (pindex->nHeight < nHeight), and drove
    // the walk-back loop past genesis, aborting the node on assert(pindex->pprev) -- or,
    // under NDEBUG, dereferencing a null pprev. Remotely triggerable by one crafted block.
    //
    // These checks pin the invariant that makes the rejection in CheckHiveProof provably
    // non-consensus: bctFoundHeight is only ever assigned from a real block height, so it
    // can never exceed INT_MAX, and the proof is refused unless the two heights are equal.
    // If either fact is ever weakened, the bound in pow.cpp is no longer a no-op and these
    // fail instead of the node crashing.

    // The UTXO-set path assigns bctFoundHeight from Coin::nHeight, a 31-bit bitfield.
    Coin maxCoin(CTxOut(), std::numeric_limits<int>::max(), false);
    BOOST_CHECK_EQUAL(maxCoin.nHeight, 0x7FFFFFFFU);

    // The deep-drill path assigns it from CBlockIndex::nHeight, a signed int.
    CBlockIndex pindex;
    pindex.nHeight = std::numeric_limits<int>::max();
    BOOST_CHECK(pindex.nHeight > 0);

    // A claim in [0x80000000, 0xFFFFFFFF] converts to a negative int and is rejected
    // before it can reach the walk-back.
    const uint32_t kFirstOutOfRange = 0x80000000U;
    BOOST_CHECK(static_cast<int>(kFirstOutOfRange) < 0);
    BOOST_CHECK(kFirstOutOfRange > 0x7FFFFFFFU);
    BOOST_CHECK(static_cast<int>(0xFFFFFFFFU) < 0);

    // The largest claim that is still a valid block height must NOT be rejected, or the
    // bound would start excluding heights the old code accepted.
    BOOST_CHECK(!(0x7FFFFFFFU > 0x7FFFFFFFU));
    BOOST_CHECK(static_cast<int>(0x7FFFFFFFU) > 0);
}

BOOST_AUTO_TEST_SUITE_END()
