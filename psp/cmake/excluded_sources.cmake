# Game sources the PSP build leaves out, relative to the repository root.
#
# The PSP replaces these at the API level instead of compiling them:
#
#   ACCESS AVE-TCP (avetcp.a 1.16.1) and the modem driver: the game's own
#   TCP/IP stack, PPP, PPPoE and the broadband adapter's EXI driver (eth.c).
#   The PSP uses the pspsdk network stack (pspnet, pspnet_inet, pspnet_apctl);
#   psp/ implements the AVE-TCP calls the game makes on top of it.
#
#   LaunchDol.cpp: boots another GameCube executable (PowerPC assembly).
set(PSO_PSP_EXCLUDED_SOURCES
    src/pso/network/NetAuthSecrets.c
    src/pso/network/NetworkTransport.c
    src/pso/network/NetConfig.c
    src/pso/network/NetworkRuntime.c
    src/pso/network/NetworkThreadRuntime.c
    src/pso/network/PppApi.c
    src/pso/network/PppChap.c
    src/pso/network/Ppp.c
    src/pso/network/NetPppLink.c
    src/pso/network/PppFsm.c
    src/pso/network/PppIpcp.c
    src/pso/network/PppLcp.c
    src/pso/network/PppBuffer.c
    src/pso/network/PppMd5.c
    src/pso/network/NetByteOrder.c
    src/pso/network/PppPap.c
    src/pso/network/PppControl.c
    src/pso/network/PppVj.c
    src/pso/network/PppVjCompress.c
    src/pso/network/PppFraming.c
    src/pso/network/NetArp.c
    src/pso/network/NetEthernet.c
    src/pso/network/NetHandlerTable.c
    src/pso/network/NetDns.c
    src/pso/network/NetIcmp.c
    src/pso/network/NetIcmp6.c
    src/pso/network/NetAddrFamily.c
    src/pso/network/NetIpv4.c
    src/pso/network/NetIpv4Route.c
    src/pso/network/NetIpv6.c
    src/pso/network/NetIpv6Route.c
    src/pso/network/NetLoopback.c
    src/pso/network/NetBufferPool.c
    src/pso/network/NetIPv6NeighborDiscovery.c
    src/pso/network/NetFragment.c
    src/pso/network/NetDispatcher.c
    src/pso/network/NetTcp.c
    src/pso/network/SocketProtocolRuntime.c
    src/pso/network/NetUdp.c
    src/pso/network/NetApi.c
    src/pso/network/NetDhcp.c
    src/pso/network/NetworkPacketRuntime.c
    src/pso/network/NetworkMessageTransport.c
    src/pso/network/NetPppoe.c
    src/pso/network/ModemSession.c
    src/pso/network/eth.c
    src/pso/network/mdm.c
    src/pso/system/LaunchDol.cpp
)
