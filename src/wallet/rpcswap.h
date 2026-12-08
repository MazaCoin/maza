// Copyright (c) 2026 The Maza Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef MAZA_WALLET_RPCSWAP_H
#define MAZA_WALLET_RPCSWAP_H

class CRPCTable;

/** Register the wallet-side atomic-swap RPC commands. */
void RegisterSwapWalletRPCCommands(CRPCTable &t);

#endif // MAZA_WALLET_RPCSWAP_H
