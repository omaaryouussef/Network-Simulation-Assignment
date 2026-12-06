#include "ns3/applications-module.h"
#include "ns3/bridge-module.h"
#include "ns3/core-module.h"
#include "ns3/csma-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"
#include "ns3/ppp-header.h"

#include <iomanip>
#include <iostream>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("FinalQuestion");

// Console capture: every frame sent on the four links during the first echo
struct Tap
{
    std::string link;
    std::string sender;
    bool csma;
};

static bool g_capture = true;

static void
Capture(const Tap* tap, Ptr<const Packet> p)
{
    if (!g_capture)
    {
        return;
    }
    Ptr<Packet> copy = p->Copy();
    uint16_t proto = 0;
    if (tap->csma)
    {
        EthernetHeader eth;
        copy->RemoveHeader(eth);
        proto = eth.GetLengthType(); // 0x0806 ARP, 0x0800 IPv4
    }
    else
    {
        PppHeader ppp;
        copy->RemoveHeader(ppp);
        proto = (ppp.GetProtocol() == 0x0021) ? 0x0800 : 0; // 0x0021 = IPv4 over PPP
    }

    std::cout << "  t=" << std::fixed << std::setprecision(6) << Simulator::Now().GetSeconds()
              << "  " << std::left << std::setw(7) << tap->link << std::setw(8) << tap->sender
              << std::right;
    if (proto == 0x0806)
    {
        ArpHeader arp;
        copy->RemoveHeader(arp);
        if (arp.IsRequest())
        {
            std::cout << "ARP request: who has " << arp.GetDestinationIpv4Address() << "? tell "
                      << arp.GetSourceIpv4Address();
        }
        else
        {
            std::cout << "ARP reply  : " << arp.GetSourceIpv4Address() << " is at "
                      << Mac48Address::ConvertFrom(arp.GetSourceHardwareAddress());
        }
    }
    else if (proto == 0x0800)
    {
        Ipv4Header ip;
        copy->PeekHeader(ip);
        std::cout << "IPv4 " << ip.GetSource() << " > " << ip.GetDestination()
                  << "  id=" << ip.GetIdentification() << "  len=" << std::setw(4)
                  << ip.GetPayloadSize() + ip.GetSerializedSize() << "  offset=" << std::setw(4)
                  << ip.GetFragmentOffset() << "  MF=" << (ip.IsLastFragment() ? 0 : 1);
    }
    std::cout << std::endl;
}

// Received datagrams (after reassembly) at the server and at the client
static std::vector<uint32_t> g_serverRx;
static std::vector<uint32_t> g_clientRx;

static void
ServerRx(Ptr<const Packet> p)
{
    g_serverRx.push_back(p->GetSize());
}

static void
ClientRx(Ptr<const Packet> p)
{
    g_clientRx.push_back(p->GetSize());
    if (g_capture)
    {
        g_capture = false;
        std::cout << "  (per-link capture shown for the first echo only; "
                     "all 5 echoes are in the PCAP files)"
                  << std::endl;
    }
}

// Returns the interface of 'node' that is on the same subnet as 'nextHop'
static uint32_t
InterfaceTowards(Ptr<Node> node, Ipv4Address nextHop)
{
    Ptr<Ipv4> ipv4 = node->GetObject<Ipv4>();
    for (uint32_t i = 1; i < ipv4->GetNInterfaces(); ++i)
    {
        Ipv4InterfaceAddress a = ipv4->GetAddress(i, 0);
        if (a.GetLocal().CombineMask(a.GetMask()) == nextHop.CombineMask(a.GetMask()))
        {
            return i;
        }
    }
    NS_FATAL_ERROR("Node " << node->GetId() << " has no interface towards " << nextHop);
    return 0;
}

// Static route on 'node' to the /24 LAN 'destNet' via 'nextHop'
static void
AddRoute(Ptr<Node> node, const char* destNet, const char* nextHop)
{
    Ipv4StaticRoutingHelper helper;
    Ptr<Ipv4StaticRouting> rt = helper.GetStaticRouting(node->GetObject<Ipv4>());
    rt->AddNetworkRouteTo(Ipv4Address(destNet),
                          Ipv4Mask("255.255.255.0"),
                          Ipv4Address(nextHop),
                          InterfaceTowards(node, Ipv4Address(nextHop)));
}

// Default route on a host via 'nextHop'
static void
SetDefault(Ptr<Node> node, const char* nextHop)
{
    Ipv4StaticRoutingHelper helper;
    Ptr<Ipv4StaticRouting> rt = helper.GetStaticRouting(node->GetObject<Ipv4>());
    rt->SetDefaultRoute(Ipv4Address(nextHop), InterfaceTowards(node, Ipv4Address(nextHop)));
}

int
main(int argc, char* argv[])
{
    uint32_t size = 3000; // UDP payload bytes

    CommandLine cmd(__FILE__);
    cmd.AddValue("size", "UDP echo payload size in bytes", size);
    cmd.Parse(argc, argv);

    std::cout.setf(std::ios::unitbuf); // keep our lines in order with the NS_LOG lines

    // A router holds packets for an address it is still resolving with ARP.
    // ns-3 keeps only 3 by default, but the first datagram reaches R3 as 5
    // fragments (and the first echo reaches R1 as 4), so the rest would be
    // dropped and the datagram could not be reassembled.
    Config::SetDefault("ns3::ArpCache::PendingQueueSize", UintegerValue(10));

    // Fill in real IPv4/UDP checksums (ns-3 leaves them 0 by default, which
    // tcpdump and Wireshark report as "bad cksum")
    GlobalValue::Bind("ChecksumEnabled", BooleanValue(true));

    // Packet transmission and reception at the applications
    LogComponentEnable("UdpEchoClientApplication", LOG_LEVEL_INFO);
    LogComponentEnable("UdpEchoServerApplication", LOG_LEVEL_INFO);

    // Nodes
    Ptr<Node> hostA = CreateObject<Node>(); // node 0
    NodeContainer routers;
    routers.Create(3);                      // nodes 1..3 = R1..R3
    Ptr<Node> hostB = CreateObject<Node>(); // node 4
    NodeContainer switches;
    switches.Create(2);                     // SwA, SwB

    auto R = [&](uint32_t i) { return routers.Get(i - 1); };

    // LANs: CSMA 100 Mbps, MTU 4000, BridgeHelper switch
    CsmaHelper csma;
    csma.SetChannelAttribute("DataRate", DataRateValue(DataRate("100Mbps")));
    csma.SetDeviceAttribute("Mtu", UintegerValue(4000));

    // Connects router and host to the switch; returns {router device, host device}
    auto buildLan = [&](Ptr<Node> router, Ptr<Node> host, Ptr<Node> sw) {
        NetDeviceContainer ends;
        NetDeviceContainer ports;
        for (Ptr<Node> n : {router, host})
        {
            NetDeviceContainer link = csma.Install(NodeContainer(n, sw));
            ends.Add(link.Get(0));
            ports.Add(link.Get(1));
        }
        BridgeHelper bridge;
        bridge.Install(sw, ports);
        return ends;
    };

    NetDeviceContainer lanA = buildLan(R(1), hostA, switches.Get(0));
    NetDeviceContainer lanB = buildLan(R(3), hostB, switches.Get(1));

    // Core links: P2P 50 Mbps, Core 1 MTU 1400, Core 2 MTU 900
    PointToPointHelper core1;
    core1.SetDeviceAttribute("DataRate", DataRateValue(DataRate("50Mbps")));
    core1.SetDeviceAttribute("Mtu", UintegerValue(1400));
    PointToPointHelper core2;
    core2.SetDeviceAttribute("DataRate", DataRateValue(DataRate("50Mbps")));
    core2.SetDeviceAttribute("Mtu", UintegerValue(900));

    NetDeviceContainer c1 = core1.Install(R(1), R(2)); // device 0 = R1, device 1 = R2
    NetDeviceContainer c2 = core2.Install(R(2), R(3)); // device 0 = R2, device 1 = R3

    // Internet stack (static routing) on all hosts and routers
    Ipv4StaticRoutingHelper staticRouting;
    InternetStackHelper stack;
    stack.SetRoutingHelper(staticRouting);
    stack.Install(hostA);
    stack.Install(routers);
    stack.Install(hostB);

    // IPv4 addresses
    Ipv4AddressHelper address;
    address.SetBase("10.66.1.0", "255.255.255.0");
    address.Assign(lanA); // R1 = .1, Host A = .2
    address.SetBase("10.66.12.0", "255.255.255.252");
    address.Assign(c1); // R1 = .1, R2 = .2
    address.SetBase("10.66.23.0", "255.255.255.252");
    address.Assign(c2); // R2 = .1, R3 = .2
    address.SetBase("10.66.3.0", "255.255.255.0");
    Ipv4InterfaceContainer lanBIf = address.Assign(lanB); // R3 = .1, Host B = .2

    // Manual static routes
    SetDefault(hostA, "10.66.1.1");            // Host A: default -> R1
    AddRoute(R(1), "10.66.3.0", "10.66.12.2"); // R1: LAN B via R2
    AddRoute(R(2), "10.66.1.0", "10.66.12.1"); // R2: LAN A via R1
    AddRoute(R(2), "10.66.3.0", "10.66.23.2"); // R2: LAN B via R3
    AddRoute(R(3), "10.66.1.0", "10.66.23.1"); // R3: LAN A via R2
    SetDefault(hostB, "10.66.3.1");            // Host B: default -> R3

    // Routing-table snapshot on the console
    Ptr<OutputStreamWrapper> out = Create<OutputStreamWrapper>(&std::cout);
    Simulator::Schedule(Seconds(1.5), [] {
        std::cout << "\n=== Routing tables at t=1.5 s ===" << std::endl;
    });
    for (Ptr<Node> n : {hostA, R(1), R(2), R(3), hostB})
    {
        Ipv4RoutingHelper::PrintRoutingTableAt(Seconds(1.5), n, out);
    }
    Simulator::Schedule(Seconds(1.9), [] {
        std::cout << "=== Packets (application log + per-link capture) ===" << std::endl;
    });

    // Applications: UDP echo server on Host B, client on Host A
    const uint16_t port = 9;
    UdpEchoServerHelper server(port);
    ApplicationContainer serverApp = server.Install(hostB);
    serverApp.Start(Seconds(1.0));
    serverApp.Stop(Seconds(12.0));
    serverApp.Get(0)->TraceConnectWithoutContext("Rx", MakeCallback(&ServerRx));

    UdpEchoClientHelper client(lanBIf.GetAddress(1), port);
    client.SetAttribute("MaxPackets", UintegerValue(5));
    client.SetAttribute("Interval", TimeValue(Seconds(1.0)));
    client.SetAttribute("PacketSize", UintegerValue(size));
    ApplicationContainer clientApp = client.Install(hostA);
    clientApp.Start(Seconds(2.0));
    clientApp.Stop(Seconds(12.0));
    clientApp.Get(0)->TraceConnectWithoutContext("Rx", MakeCallback(&ClientRx));

    // PCAP (one file per link) and ASCII traces on both LANs and both core links
    std::string prefix = "finalquestion-" + std::to_string(size);
    csma.EnablePcap(prefix + "-1-LanA.pcap", lanA.Get(1), false, true);  // at Host A
    core1.EnablePcap(prefix + "-2-Core1.pcap", c1.Get(0), false, true);  // at R1
    core2.EnablePcap(prefix + "-3-Core2.pcap", c2.Get(0), false, true);  // at R2
    csma.EnablePcap(prefix + "-4-LanB.pcap", lanB.Get(1), false, true);  // at Host B

    AsciiTraceHelper ascii;
    Ptr<OutputStreamWrapper> tr = ascii.CreateFileStream(prefix + ".tr");
    csma.EnableAscii(tr, lanA);
    core1.EnableAscii(tr, c1);
    core2.EnableAscii(tr, c2);
    csma.EnableAscii(tr, lanB);

    // Console capture on the sending device of every link direction
    static const std::vector<Tap> taps = {{"LAN A", "Host A", true},
                                          {"LAN A", "R1", true},
                                          {"Core 1", "R1", false},
                                          {"Core 1", "R2", false},
                                          {"Core 2", "R2", false},
                                          {"Core 2", "R3", false},
                                          {"LAN B", "R3", true},
                                          {"LAN B", "Host B", true}};
    std::vector<Ptr<NetDevice>> tapDevs =
        {lanA.Get(1), lanA.Get(0), c1.Get(0), c1.Get(1), c2.Get(0), c2.Get(1), lanB.Get(0),
         lanB.Get(1)};
    for (size_t i = 0; i < taps.size(); ++i)
    {
        tapDevs[i]->TraceConnectWithoutContext("PhyTxBegin", MakeBoundCallback(&Capture, &taps[i]));
    }

    std::cout << "=== Part (d): UDP echo, payload " << size << " bytes, MTU LAN 4000 / Core 1 1400"
              << " / Core 2 900 ===" << std::endl;

    Simulator::Stop(Seconds(12.0));
    Simulator::Run();

    // Result
    auto allSize = [&](const std::vector<uint32_t>& v) {
        for (uint32_t s : v)
        {
            if (s != size)
            {
                return false;
            }
        }
        return !v.empty();
    };
    std::cout << "\n=== Result ===" << std::endl;
    std::cout << "Host B received " << g_serverRx.size() << " datagrams of " << size << " bytes -> "
              << (g_serverRx.size() == 5 && allSize(g_serverRx) ? "complete payload" : "INCOMPLETE")
              << std::endl;
    std::cout << "Host A received " << g_clientRx.size() << " echo replies of " << size << " bytes -> "
              << (g_clientRx.size() == 5 && allSize(g_clientRx) ? "complete payload" : "INCOMPLETE")
              << std::endl;

    std::cout << "\n=== Generated traces ===" << std::endl;
    for (const char* f : {"-1-LanA.pcap", "-2-Core1.pcap", "-3-Core2.pcap", "-4-LanB.pcap", ".tr"})
    {
        std::cout << "  " << prefix << f << std::endl;
    }

    Simulator::Destroy();
    return 0;
}
