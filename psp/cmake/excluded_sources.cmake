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
#
#   CRI's ADX player (ADXT), its decoder, its stream controller (LSC) and its
#   GameCube output (GCRNA, over MusyX streams): the PSP plays the streams as
#   MP3 with sceMp3 (psp/src/audio/mp3_stream.cpp, which implements the ADXT
#   functions the game calls). CRI's file system (ADXF, AdxStream, CvFs) stays.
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
    src/pso/audio/AdxAiff.cpp
    src/pso/audio/AdxAu.cpp
    src/pso/audio/AdxBsc.cpp
    src/pso/audio/AdxSpsd.cpp
    src/pso/audio/AdxAmp.cpp
    src/pso/audio/AdxHeader.cpp
    src/pso/audio/AdxDecode4.cpp
    src/pso/audio/AdxEncoder.cpp
    src/pso/audio/AdxTalk.cpp
    src/pso/audio/AdxtStart.cpp
    src/pso/audio/AdxtServer.cpp
    src/pso/audio/AdxExpand.cpp
    src/pso/audio/AdxtInit.cpp
    src/pso/audio/AdxtEntryAfs.cpp
    src/pso/audio/AdxUiBridge.cpp
    src/pso/audio/AdxRnaInitBuffer.cpp
    src/pso/audio/GcrnaBridgeLoop.cpp
    src/pso/audio/AdxRnaStreamId.cpp
    src/pso/audio/GcrnaBridgeStatus.cpp
    src/pso/audio/GcrnaBridgePanId.cpp
    src/pso/audio/GcrnaBridgeReady.cpp
    src/pso/audio/GcrnaBridge.cpp
    src/pso/audio/LscLog.cpp
    src/pso/audio/LscStream.cpp
    src/pso/audio/LscInit.cpp
    src/pso/audio/LscServer.cpp
    src/pso/audio/GcrnaStreamControl.cpp
    src/pso/audio/GcrnaStream.cpp
    src/pso/audio/GcrnaError.cpp
    # MusyX's GameCube hardware layer (DSP, AI, ARAM): psp/src/audio/musyx_sas.c
    src/musyx/runtime/hw_dspctrl.c
    src/musyx/runtime/hw_dolphin.c
    src/musyx/runtime/hw_aramdma.c
    src/musyx/runtime/dsp_import.c
)
