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

NS_LOG_COMPONENT_DEFINE("Q4OspfFailure");

// Link failure / restore: both interfaces of R3<->R5 down/up, then recompute
static void
SetLinkState(Ptr<Ipv4> a, uint32_t ifA, Ptr<Ipv4> b, uint32_t ifB, bool up)
{
    if (up)
    {
        a->SetUp(ifA);
        b->SetUp(ifB);
    }
    else
    {
        a->SetDown(ifA);
        b->SetDown(ifB);
    }
    Ipv4GlobalRoutingHelper::RecomputeRoutingTables();
    std::cout << "*** t=" << Simulator::Now().GetSeconds() << " s: link R3<->R5 "
              << (up ? "RESTORED (interfaces up)" : "FAILED (interfaces down)")
              << " -> Global Routing recomputed" << std::endl;
}

// Sink progress every 2 s, with the path the data took into R7 in that interval
static Ptr<PacketSink> g_sink;
static uint64_t g_maxBytes = 0;
static uint64_t g_lastRx = 0;
static uint32_t g_viaR4 = 0; // data packets entering R7 from R4 (slow path)
static uint32_t g_viaR6 = 0; // data packets entering R7 from R6 (fast path)
static bool g_done = false;

static void
CountData(uint32_t* counter, Ptr<const Packet> p)
{
    if (p->GetSize() > 500) // TCP data segments only (not ACKs)
    {
        (*counter)++;
    }
}

static void
SinkRx(Ptr<const Packet>, const Address&)
{
    if (!g_done && g_sink->GetTotalRx() >= g_maxBytes)
    {
        g_done = true;
        std::cout << "*** t=" << Simulator::Now().GetSeconds() << " s: transfer COMPLETE ("
                  << g_sink->GetTotalRx() << " bytes received)" << std::endl;
    }
}

static void
Progress(double interval)
{
    uint64_t rx = g_sink->GetTotalRx();
    double mbps = (rx - g_lastRx) * 8.0 / interval / 1e6;
    std::string path = (g_viaR4 && g_viaR6) ? "fast and slow"
                       : g_viaR6            ? "fast R1-R3-R5-R6-R7"
                       : g_viaR4            ? "slow R1-R2-R4-R7"
                                            : "-";

    std::cout << "t=" << std::setw(7) << Simulator::Now().GetSeconds() << " s  received "
              << std::setw(9) << rx / 1048576.0 << " MiB  last 2 s: " << std::setw(7) << mbps
              << " Mbps  path: " << path << std::endl;

    g_lastRx = rx;
    g_viaR4 = g_viaR6 = 0;
    if (!g_done)
    {
        Simulator::Schedule(Seconds(interval), &Progress, interval);
    }
    else
    {
        std::cout << "(progress printing stops: file fully delivered)" << std::endl;
    }
}

int
main(int argc, char* argv[])
{
    uint32_t fastMetric = 2;
    const uint32_t slowMetric = 9;
    double stopTime = 115.0;
    const double failTime = 18.0;
    const double restoreTime = 43.0;
    const uint32_t maxMiB = 300;

    CommandLine cmd(__FILE__);
    cmd.AddValue("fastMetric", "Metric of every fast-path core link", fastMetric);
    cmd.AddValue("stopTime", "Simulation stop time in seconds", stopTime);
    cmd.Parse(argc, argv);

    g_maxBytes = uint64_t(maxMiB) * 1024 * 1024;

    // TCP segment size = SendSize, so each 1448-byte write is one TCP segment
    // (ns-3 default is 536 bytes)
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1448));

    // Nodes
    Ptr<Node> hostA = CreateObject<Node>(); // node 0
    NodeContainer routers;
    routers.Create(7);                      // nodes 1..7 = R1..R7
    Ptr<Node> hostB = CreateObject<Node>(); // node 8
    NodeContainer switches;
    switches.Create(2);                     // SwA, SwB

    auto R = [&](uint32_t i) { return routers.Get(i - 1); };

    // LANs (CSMA + BridgeHelper switch)
    CsmaHelper csma;
    csma.SetChannelAttribute("DataRate", DataRateValue(DataRate("100Mbps")));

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
    NetDeviceContainer lanB = buildLan(R(7), hostB, switches.Get(1));

    // Core point-to-point links
    PointToPointHelper slow;
    slow.SetDeviceAttribute("DataRate", DataRateValue(DataRate("20Mbps")));
    slow.SetChannelAttribute("Delay", TimeValue(MilliSeconds(5)));
    PointToPointHelper fast;
    fast.SetDeviceAttribute("DataRate", DataRateValue(DataRate("60Mbps")));
    fast.SetChannelAttribute("Delay", TimeValue(MilliSeconds(5)));

    struct CoreLink
    {
        uint32_t a, b; // routers, a < b
        bool isFast;
        NetDeviceContainer devs;
    };

    std::vector<CoreLink> core = {{1, 2, false, {}},
                                  {2, 4, false, {}},
                                  {4, 7, false, {}},
                                  {1, 3, true, {}},
                                  {3, 5, true, {}},
                                  {5, 6, true, {}},
                                  {6, 7, true, {}}};
    for (auto& l : core)
    {
        l.devs = (l.isFast ? fast : slow).Install(R(l.a), R(l.b)); // device 0 = lower router
    }

    // Internet stack
    // Routers: Global Routing (+ static for directly connected networks)
    Ipv4StaticRoutingHelper staticRouting;
    Ipv4GlobalRoutingHelper globalRouting;
    Ipv4ListRoutingHelper list;
    list.Add(staticRouting, 0);
    list.Add(globalRouting, -10);

    InternetStackHelper routerStack;
    routerStack.SetRoutingHelper(list);
    routerStack.Install(routers);

    // End hosts: static routing only (default route)
    InternetStackHelper hostStack;
    hostStack.SetRoutingHelper(staticRouting);
    hostStack.Install(hostA);
    hostStack.Install(hostB);

    // IPv4 addresses
    Ipv4AddressHelper address;
    address.SetBase("10.54.1.0", "255.255.255.0");
    address.Assign(lanA); // R1 = .1, Host A = .2
    address.SetBase("10.54.7.0", "255.255.255.0");
    Ipv4InterfaceContainer lanBIf = address.Assign(lanB); // R7 = .1, Host B = .2

    for (auto& l : core)
    {
        std::string net = "10.54." + std::to_string(l.a * 10 + l.b) + ".0";
        address.SetBase(net.c_str(), "255.255.255.252");
        address.Assign(l.devs); // lower-numbered router = .1, other = .2
    }

    // Per-interface metrics (both ends of each core link)
    for (auto& l : core)
    {
        uint16_t metric = l.isFast ? fastMetric : slowMetric;
        for (uint32_t i = 0; i < 2; ++i)
        {
            Ptr<Node> n = l.devs.Get(i)->GetNode();
            Ptr<Ipv4> ipv4 = n->GetObject<Ipv4>();
            ipv4->SetMetric(ipv4->GetInterfaceForDevice(l.devs.Get(i)), metric);
        }
    }

    // Routing
    // Hosts: default route to the local router
    Ipv4StaticRoutingHelper helper;
    helper.GetStaticRouting(hostA->GetObject<Ipv4>())->SetDefaultRoute("10.54.1.1", 1);
    helper.GetStaticRouting(hostB->GetObject<Ipv4>())->SetDefaultRoute("10.54.7.1", 1);

    // Routers: shortest paths on the metrics
    Ipv4GlobalRoutingHelper::PopulateRoutingTables();

    uint32_t fastCost = 4 * fastMetric;
    uint32_t slowCost = 3 * slowMetric;

    // Applications
    const uint16_t port = 5000;
    PacketSinkHelper sinkHelper("ns3::TcpSocketFactory",
                                InetSocketAddress(Ipv4Address::GetAny(), port));
    ApplicationContainer sinkApp = sinkHelper.Install(hostB);
    sinkApp.Start(Seconds(1.0));
    sinkApp.Stop(Seconds(stopTime));
    g_sink = DynamicCast<PacketSink>(sinkApp.Get(0));
    g_sink->TraceConnectWithoutContext("Rx", MakeCallback(&SinkRx));

    BulkSendHelper bulk("ns3::TcpSocketFactory", InetSocketAddress(lanBIf.GetAddress(1), port));
    bulk.SetAttribute("MaxBytes", UintegerValue(g_maxBytes));
    bulk.SetAttribute("SendSize", UintegerValue(1448));
    ApplicationContainer srcApp = bulk.Install(hostA);
    srcApp.Start(Seconds(1.2));
    srcApp.Stop(Seconds(stopTime));

    // Link failure and restore (R3<->R5)
    const CoreLink& l35 = core[4];
    Ptr<Ipv4> ipR3 = R(3)->GetObject<Ipv4>();
    Ptr<Ipv4> ipR5 = R(5)->GetObject<Ipv4>();
    uint32_t ifR3 = ipR3->GetInterfaceForDevice(l35.devs.Get(0));
    uint32_t ifR5 = ipR5->GetInterfaceForDevice(l35.devs.Get(1));
    Simulator::Schedule(Seconds(failTime), &SetLinkState, ipR3, ifR3, ipR5, ifR5, false);
    Simulator::Schedule(Seconds(restoreTime), &SetLinkState, ipR3, ifR3, ipR5, ifR5, true);

    // Routing tables to file
    std::string fname = "q4-routes-fastMetric" + std::to_string(fastMetric) + ".txt";
    Ptr<OutputStreamWrapper> rt = Create<OutputStreamWrapper>(fname, std::ios::out);
    for (double t : {14.0, 25.0, 55.0})
    {
        for (uint32_t i = 1; i <= 7; ++i)
        {
            Ipv4RoutingHelper::PrintRoutingTableAt(Seconds(t), R(i), rt);
        }
    }

    // Progress: data entering R7 via R4 (slow) or R6 (fast)
    // core[2] = R4<->R7, core[6] = R6<->R7; device 1 is R7's end of both
    core[2].devs.Get(1)->TraceConnectWithoutContext("PhyRxEnd",
                                                    MakeBoundCallback(&CountData, &g_viaR4));
    core[6].devs.Get(1)->TraceConnectWithoutContext("PhyRxEnd",
                                                    MakeBoundCallback(&CountData, &g_viaR6));
    Simulator::Schedule(Seconds(2.0), &Progress, 2.0);

    // FlowMonitor
    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "=== Part (c): Global Routing, 300 MiB, fast metric " << fastMetric
              << ", slow metric " << slowMetric << ", stop " << stopTime << " s ===" << std::endl;
    std::cout << "Core path costs: fast R1-R3-R5-R6-R7 = 4 x " << fastMetric << " = " << fastCost
              << ",  slow R1-R2-R4-R7 = 3 x " << slowMetric << " = " << slowCost
              << "  -> preferred: " << (fastCost < slowCost ? "FAST" : "SLOW") << " path"
              << std::endl;

    Simulator::Stop(Seconds(stopTime));
    Simulator::Run();

    // Results
    uint64_t rx = g_sink->GetTotalRx();
    std::cout << "\nfinal BytesReceived = " << rx << " (" << rx / 1048576.0 << " MiB) -> "
              << (rx == g_maxBytes ? "full file received" : "file INCOMPLETE") << std::endl;

    std::cout << "\n--- FlowMonitor summary ---" << std::endl;
    monitor->CheckForLostPackets();
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    double dataThr = 0;
    double dataDelay = 0;
    double dataLoss = 0;
    for (const auto& [id, s] : monitor->GetFlowStats())
    {
        Ipv4FlowClassifier::FiveTuple t = classifier->FindFlow(id);
        double duration = (s.timeLastRxPacket - s.timeFirstTxPacket).GetSeconds();
        double thr = duration > 0 ? s.rxBytes * 8.0 / duration / 1e6 : 0;
        double delay = s.rxPackets > 0 ? s.delaySum.GetSeconds() / s.rxPackets * 1000 : 0;
        double loss = s.txPackets > 0 ? 100.0 * s.lostPackets / s.txPackets : 0;
        bool isData = (t.destinationPort == port);

        std::cout << "Flow " << id << ": " << t.sourceAddress << ":" << t.sourcePort << " -> "
                  << t.destinationAddress << ":" << t.destinationPort
                  << (isData ? "  (TCP data, A->B)" : "  (TCP ACKs, B->A)") << std::endl;
        std::cout << "  Tx packets / bytes  : " << s.txPackets << " / " << s.txBytes << std::endl;
        std::cout << "  Rx packets / bytes  : " << s.rxPackets << " / " << s.rxBytes << std::endl;
        std::cout << "  Lost packets        : " << s.lostPackets << " (" << loss << " %)"
                  << std::endl;
        std::cout << "  Avg end-to-end delay: " << delay << " ms" << std::endl;
        std::cout << "  Throughput          : " << thr << " Mbps (over " << duration << " s)"
                  << std::endl;

        if (isData)
        {
            dataThr = thr;
            dataDelay = delay;
            dataLoss = loss;
        }
    }

    std::cout << "\n--- Final summary (TCP data flow A->B) ---" << std::endl;
    std::cout << "Throughput : " << dataThr << " Mbps" << std::endl;
    std::cout << "Avg delay  : " << dataDelay << " ms" << std::endl;
    std::cout << "Packet loss: " << dataLoss << " %" << std::endl;
    std::cout << "(routing tables at 14, 25, 55 s written to " << fname << ")" << std::endl;

    Simulator::Destroy();
    return 0;
}
