#include "ns3/applications-module.h"
#include "ns3/bridge-module.h"
#include "ns3/core-module.h"
#include "ns3/csma-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/point-to-point-module.h"

#include <iomanip>
#include <iostream>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("Q2c");

// ---------------------------------------------------------------------------
// Packets/bytes sent in each direction of every router-to-router link
// (used as evidence of the forward and return paths)
struct LinkCounter
{
    std::string name;
    uint64_t packets = 0;
    uint64_t bytes = 0;
};

static std::vector<LinkCounter> g_links;

static void
LinkTx(uint32_t index, Ptr<const Packet> p)
{
    g_links[index].packets++;
    g_links[index].bytes += p->GetSize();
}

// ---------------------------------------------------------------------------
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

// ---------------------------------------------------------------------------
int
main(int argc, char* argv[])
{
    uint32_t maxMiB = 64;
    double stopTime = 45.0;

    CommandLine cmd(__FILE__);
    cmd.AddValue("maxMiB", "BulkSend MaxBytes in MiB", maxMiB);
    cmd.Parse(argc, argv);

    const uint64_t maxBytes = uint64_t(maxMiB) * 1024 * 1024;

    // TCP segment size = SendSize, so each 1448-byte write is one TCP segment
    // (ns-3 default is 536 bytes)
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1448));

    // ---------------- Nodes ----------------
    Ptr<Node> hostA = CreateObject<Node>(); // node 0
    NodeContainer routers;
    routers.Create(6);                      // nodes 1..6 = R1..R6
    Ptr<Node> hostB = CreateObject<Node>(); // node 7
    NodeContainer switches;
    switches.Create(2);                     // SwA, SwB

    auto R = [&](uint32_t i) { return routers.Get(i - 1); };

    // ---------------- LANs (CSMA + BridgeHelper switch) ----------------
    CsmaHelper csma;
    csma.SetChannelAttribute("DataRate", DataRateValue(DataRate("80Mbps")));
    csma.SetChannelAttribute("Delay", TimeValue(MicroSeconds(8)));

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
    NetDeviceContainer lanB = buildLan(R(6), hostB, switches.Get(1));

    // ---------------- Core point-to-point links ----------------
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", DataRateValue(DataRate("30Mbps")));
    p2p.SetChannelAttribute("Delay", TimeValue(MilliSeconds(4)));

    const std::vector<std::pair<uint32_t, uint32_t>> coreLinks =
        {{1, 2}, {1, 3}, {2, 3}, {2, 4}, {3, 5}, {4, 5}, {4, 6}, {5, 6}};

    std::vector<NetDeviceContainer> coreDevs;
    for (const auto& [a, b] : coreLinks)
    {
        coreDevs.push_back(p2p.Install(R(a), R(b))); // device 0 = lower-numbered router
    }

    // ---------------- Internet stack (static routing only) ----------------
    Ipv4StaticRoutingHelper staticRouting;
    InternetStackHelper stack;
    stack.SetRoutingHelper(staticRouting);
    stack.Install(hostA);
    stack.Install(routers);
    stack.Install(hostB);

    // ---------------- IPv4 addresses ----------------
    Ipv4AddressHelper address;
    address.SetBase("10.22.1.0", "255.255.255.0");
    address.Assign(lanA); // R1 = .1, Host A = .2
    address.SetBase("10.22.6.0", "255.255.255.0");
    Ipv4InterfaceContainer lanBIf = address.Assign(lanB); // R6 = .1, Host B = .2

    for (size_t k = 0; k < coreLinks.size(); ++k)
    {
        const auto& [a, b] = coreLinks[k];
        std::string net = "10.22." + std::to_string(a * 10 + b) + ".0";
        address.SetBase(net.c_str(), "255.255.255.252");
        address.Assign(coreDevs[k]); // lower-numbered router = .1, other = .2
    }

    // ---------------- Static routes ----------------
    SetDefault(hostA, "10.22.1.1");             // Host A: default -> R1
    AddRoute(R(1), "10.22.6.0", "10.22.13.2");  // R1: LAN B via R3
    AddRoute(R(2), "10.22.1.0", "10.22.12.1");  // R2: LAN A via R1
    AddRoute(R(2), "10.22.6.0", "10.22.24.2");  // R2: LAN B via R4
    AddRoute(R(3), "10.22.1.0", "10.22.13.1");  // R3: LAN A via R1
    AddRoute(R(3), "10.22.6.0", "10.22.35.2");  // R3: LAN B via R5
    AddRoute(R(4), "10.22.1.0", "10.22.24.1");  // R4: LAN A via R2
    AddRoute(R(4), "10.22.6.0", "10.22.46.2");  // R4: LAN B via R6
    AddRoute(R(5), "10.22.1.0", "10.22.35.1");  // R5: LAN A via R3
    AddRoute(R(5), "10.22.6.0", "10.22.56.2");  // R5: LAN B via R6
    AddRoute(R(6), "10.22.1.0", "10.22.46.1");  // R6: LAN A via R4
    SetDefault(hostB, "10.22.6.1");             // Host B: default -> R6

    Ptr<OutputStreamWrapper> routes = Create<OutputStreamWrapper>("q2c-routes.txt", std::ios::out);
    Ipv4RoutingHelper::PrintRoutingTableAllAt(Seconds(1.0), routes);

    // ---------------- Applications ----------------
    const uint16_t port = 5000;
    Ipv4Address hostBAddr = lanBIf.GetAddress(1);

    PacketSinkHelper sinkHelper("ns3::TcpSocketFactory",
                                InetSocketAddress(Ipv4Address::GetAny(), port));
    ApplicationContainer sinkApp = sinkHelper.Install(hostB);
    sinkApp.Start(Seconds(1.0));
    sinkApp.Stop(Seconds(stopTime));

    BulkSendHelper bulk("ns3::TcpSocketFactory", InetSocketAddress(hostBAddr, port));
    bulk.SetAttribute("MaxBytes", UintegerValue(maxBytes));
    bulk.SetAttribute("SendSize", UintegerValue(1448));
    ApplicationContainer srcApp = bulk.Install(hostA);
    srcApp.Start(Seconds(1.2));
    srcApp.Stop(Seconds(stopTime));

    // ---------------- Path evidence: per-direction counters on core links ----------------
    for (size_t k = 0; k < coreLinks.size(); ++k)
    {
        const auto& [a, b] = coreLinks[k];
        for (uint32_t d = 0; d < 2; ++d)
        {
            uint32_t from = (d == 0) ? a : b;
            uint32_t to = (d == 0) ? b : a;
            g_links.push_back({"R" + std::to_string(from) + "->R" + std::to_string(to)});
            coreDevs[k].Get(d)->TraceConnectWithoutContext(
                "PhyTxEnd",
                MakeBoundCallback(&LinkTx, uint32_t(g_links.size() - 1)));
        }
    }

    // ---------------- FlowMonitor ----------------
    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    Simulator::Stop(Seconds(stopTime));
    Simulator::Run();

    // ---------------- Results ----------------
    uint64_t rx = DynamicCast<PacketSink>(sinkApp.Get(0))->GetTotalRx();

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "\n MaxBytes = " << maxMiB << " MiB (" << maxBytes << " bytes) ===\n";
    std::cout << "BytesReceived = " << rx << " (" << rx / 1048576.0 << " MiB) -> "
              << (rx == maxBytes ? "transfer COMPLETE" : "transfer INCOMPLETE") << "\n";

    std::cout << "\n--- FlowMonitor summary ---\n";
    monitor->CheckForLostPackets();
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    uint64_t totTxP = 0, totRxP = 0, totTxB = 0, totRxB = 0;
    for (const auto& [id, s] : monitor->GetFlowStats())
    {
        Ipv4FlowClassifier::FiveTuple t = classifier->FindFlow(id);
        double duration = (s.timeLastRxPacket - s.timeFirstTxPacket).GetSeconds();
        double thr = duration > 0 ? s.rxBytes * 8.0 / duration / 1e6 : 0;
        double delay = s.rxPackets > 0 ? s.delaySum.GetSeconds() / s.rxPackets * 1000 : 0;
        double loss = s.txPackets > 0 ? 100.0 * s.lostPackets / s.txPackets : 0;

        std::cout << "Flow " << id << ": " << t.sourceAddress << ":" << t.sourcePort << " -> "
                  << t.destinationAddress << ":" << t.destinationPort
                  << (t.destinationPort == port ? "  (TCP data, A->B)" : "  (TCP ACKs, B->A)")
                  << "\n";
        std::cout << "  Tx packets / bytes : " << s.txPackets << " / " << s.txBytes << "\n";
        std::cout << "  Rx packets / bytes : " << s.rxPackets << " / " << s.rxBytes << "\n";
        std::cout << "  Lost packets       : " << s.lostPackets << " (" << loss << " %)\n";
        std::cout << "  Avg end-to-end delay: " << delay << " ms\n";
        std::cout << "  Throughput         : " << thr << " Mbps (over " << duration << " s)\n";

        totTxP += s.txPackets;
        totRxP += s.rxPackets;
        totTxB += s.txBytes;
        totRxB += s.rxBytes;
    }
    std::cout << "Total: Tx " << totTxP << " pkts / " << totTxB << " B, Rx " << totRxP
              << " pkts / " << totRxB << " B\n";

    std::cout << "\n--- packets sent on each core link ---\n";
    for (const auto& l : g_links)
    {
        std::string role = l.packets == 0                     ? "unused"
                           : (l.bytes / l.packets > 500)      ? "TCP data"
                                                               : "TCP ACKs";
        std::cout << "  " << std::left << std::setw(8) << l.name << std::right << std::setw(9)
                  << l.packets << " pkts " << std::setw(12) << l.bytes << " B   " << role
                  << "\n";
    }

    Simulator::Destroy();
    return 0;
}
