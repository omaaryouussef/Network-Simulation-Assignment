#include "ns3/applications-module.h"
#include "ns3/bridge-module.h"
#include "ns3/core-module.h"
#include "ns3/csma-module.h"
#include "ns3/flow-monitor-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"
#include "ns3/olsr-module.h"
#include "ns3/point-to-point-module.h"

#include <iomanip>
#include <iostream>

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("Part3Olsr");

// Two-way packet-drop failure: a 100 % packet error model on both ends of a link
struct FailableLink
{
    std::string name;
    Ptr<RateErrorModel> em[2];
};

static void
MakeFailable(FailableLink& link, const std::string& name, NetDeviceContainer devs)
{
    link.name = name;
    for (uint32_t i = 0; i < 2; ++i)
    {
        link.em[i] = CreateObject<RateErrorModel>();
        link.em[i]->SetAttribute("ErrorRate", DoubleValue(1.0));
        link.em[i]->SetAttribute("ErrorUnit", EnumValue(RateErrorModel::ERROR_UNIT_PACKET));
        link.em[i]->Disable(); // link starts up
        devs.Get(i)->SetAttribute("ReceiveErrorModel", PointerValue(link.em[i]));
    }
}

static void
SetLinkState(FailableLink* link, bool fail)
{
    for (auto& em : link->em)
    {
        fail ? em->Enable() : em->Disable();
    }
    std::cout << "*** t=" << Simulator::Now().GetSeconds() << " s: link " << link->name
              << (fail ? " FAILED (all packets dropped in both directions)" : " RESTORED")
              << std::endl;
}

// Sink progress every 2 s, with the path the data took into R4 in that interval
static Ptr<PacketSink> g_sink;
static uint64_t g_maxBytes = 0;
static uint64_t g_lastRx = 0;
static uint32_t g_viaR2 = 0; // data packets entering R4 from R2 (path 1)
static uint32_t g_viaR5 = 0; // data packets entering R4 from R5 (path 2)
static bool g_done = false;

static void
CountData(uint32_t* counter, Ptr<const Packet> p)
{
    if (p->GetSize() > 500) // TCP data segments only (not OLSR or ACKs)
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
    std::string path = (g_viaR2 && g_viaR5) ? "R1-R2-R4 and R1-R3-R5-R4"
                       : g_viaR2            ? "R1-R2-R4"
                       : g_viaR5            ? "R1-R3-R5-R4"
                                            : "-";

    std::cout << "t=" << std::setw(5) << Simulator::Now().GetSeconds() << " s  received "
              << std::setw(9) << rx / 1048576.0 << " MiB  last 2 s: " << std::setw(7) << mbps
              << " Mbps  path: " << path;
    if (rx == g_lastRx && !g_done)
    {
        std::cout << "   <-- STALLED";
    }
    std::cout << std::endl;

    g_lastRx = rx;
    g_viaR2 = g_viaR5 = 0;
    if (!g_done)
    {
        Simulator::Schedule(Seconds(interval), &Progress, interval);
    }
    else
    {
        std::cout << "(progress printing stops: file fully delivered)" << std::endl;
    }
}

// Returns the OLSR instance inside a router's list routing
static Ptr<olsr::RoutingProtocol>
GetOlsr(Ptr<Node> node)
{
    Ptr<Ipv4ListRouting> list =
        DynamicCast<Ipv4ListRouting>(node->GetObject<Ipv4>()->GetRoutingProtocol());
    int16_t priority;
    for (uint32_t i = 0; i < list->GetNRoutingProtocols(); ++i)
    {
        Ptr<olsr::RoutingProtocol> o =
            DynamicCast<olsr::RoutingProtocol>(list->GetRoutingProtocol(i, priority));
        if (o)
        {
            return o;
        }
    }
    NS_FATAL_ERROR("No OLSR on node " << node->GetId());
    return nullptr;
}

int main(int argc, char* argv[])
{
     double fail1 = 20.0; // first failure (R2<->R4)
     const double restore1 =32.0;
    const double fail2 =50.0; // second failure (R1<->R2)
    const double restore2 =62.0;
    const double stopTime =140.0;
    const uint32_t maxMiB =180;

    CommandLine cmd(__FILE__);
    cmd.AddValue("fail1", "Time (s) of the first failure, link R2<->R4", fail1);
    cmd.Parse(argc, argv);

    g_maxBytes = uint64_t(maxMiB) * 1024 * 1024;

    // TCP segment size = SendSize, so each 1448-byte write is one TCP segment (ns-3 default is 536 bytes)
    Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1448));

    // SYN retransmission timeout = 1 s (RFC 6298; ns-3 default is the older 3 s).
    // OLSR needs ~10.5 s to build the R1<->R4 routes, so the SYNs sent before that
    // are dropped; with 1 s the retries are at 2.2, 4.2, 8.2, 16.2 s and the
    // connection opens before the first failure (with 3 s: 4.2, 10.2, 22.2, 46.2 s).
    Config::SetDefault("ns3::TcpSocket::ConnTimeout", TimeValue(Seconds(1)));

    // Nodes
    Ptr<Node> hostA = CreateObject<Node>(); // node 0
    NodeContainer routers;
    routers.Create(5);                      // nodes 1..5 = R1..R5
    Ptr<Node> hostB = CreateObject<Node>(); // node 6
    NodeContainer switches;
    switches.Create(2);                     // SwA, SwB

    auto R = [&](uint32_t i) { return routers.Get(i - 1); };

    // LANs (CSMA + BridgeHelper switch)
    CsmaHelper csma;
    csma.SetChannelAttribute("DataRate", DataRateValue(DataRate("100Mbps")));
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
    NetDeviceContainer lanB = buildLan(R(4), hostB, switches.Get(1));

    // Core point-to-point links
    PointToPointHelper p2p;
    p2p.SetDeviceAttribute("DataRate", DataRateValue(DataRate("20Mbps")));
    p2p.SetChannelAttribute("Delay", TimeValue(MilliSeconds(5)));

    NetDeviceContainer d12 = p2p.Install(R(1), R(2));
    NetDeviceContainer d24 = p2p.Install(R(2), R(4));
    NetDeviceContainer d13 = p2p.Install(R(1), R(3));
    NetDeviceContainer d35 = p2p.Install(R(3), R(5));
    NetDeviceContainer d45 = p2p.Install(R(4), R(5));

    // Internet stack 
    // Routers: OLSR (+ static for directly connected networks)
    OlsrHelper olsr;
    olsr.ExcludeInterface(R(1), 1); // interface 1 = LAN A (no OLSR neighbours there)
    olsr.ExcludeInterface(R(4), 1); // interface 1 = LAN B
    Ipv4StaticRoutingHelper staticRouting;
    Ipv4ListRoutingHelper list;
    list.Add(staticRouting, 0);
    list.Add(olsr, 10);

    InternetStackHelper routerStack;
    routerStack.SetRoutingHelper(list);
    routerStack.Install(routers);

    // End hosts: static routing only
    InternetStackHelper hostStack;
    hostStack.Install(hostA);
    hostStack.Install(hostB);

    // IPv4 addresses (LANs first, so LAN = interface 1) 
    Ipv4AddressHelper address;
    address.SetBase("10.33.1.0", "255.255.255.0");
    address.Assign(lanA); // R1 = .1, Host A = .2
    address.SetBase("10.33.4.0", "255.255.255.0");
    Ipv4InterfaceContainer lanBIf = address.Assign(lanB); // R4 = .1, Host B = .2

    address.SetBase("10.33.12.0", "255.255.255.252");
    address.Assign(d12);
    address.SetBase("10.33.24.0", "255.255.255.252");
    address.Assign(d24);
    address.SetBase("10.33.13.0", "255.255.255.252");
    address.Assign(d13);
    address.SetBase("10.33.35.0", "255.255.255.252");
    address.Assign(d35);
    address.SetBase("10.33.45.0", "255.255.255.252");
    address.Assign(d45);

    NS_ASSERT(R(1)->GetObject<Ipv4>()->GetInterfaceForDevice(lanA.Get(0)) == 1);
    NS_ASSERT(R(4)->GetObject<Ipv4>()->GetInterfaceForDevice(lanB.Get(0)) == 1);

    // Hosts: default route to the local router
    Ipv4StaticRoutingHelper helper;
    helper.GetStaticRouting(hostA->GetObject<Ipv4>())->SetDefaultRoute("10.33.1.1", 1);
    helper.GetStaticRouting(hostB->GetObject<Ipv4>())->SetDefaultRoute("10.33.4.1", 1);

    // R1 and R4 announce their LANs to the OLSR network (HNA messages)
    GetOlsr(R(1))->AddHostNetworkAssociation("10.33.1.0", "255.255.255.0");
    GetOlsr(R(4))->AddHostNetworkAssociation("10.33.4.0", "255.255.255.0");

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

    // Link failures and restores 
    FailableLink l24;
    FailableLink l12;
    MakeFailable(l24, "R2<->R4", d24);
    MakeFailable(l12, "R1<->R2", d12);
    Simulator::Schedule(Seconds(fail1), &SetLinkState, &l24, true);
    Simulator::Schedule(Seconds(restore1), &SetLinkState, &l24, false);
    Simulator::Schedule(Seconds(fail2), &SetLinkState, &l12, true);
    Simulator::Schedule(Seconds(restore2), &SetLinkState, &l12, false);

    // OLSR routing tables to file
    std::ostringstream fname;
    fname << "part3_olsr-routes-fail" << fail1 << "s.txt";
    Ptr<OutputStreamWrapper> rt = Create<OutputStreamWrapper>(fname.str(), std::ios::out);
    for (double t : {16.0, 28.0, 40.0, 58.0, 74.0})
    {
        for (uint32_t i = 1; i <= 5; ++i)
        {
            Ipv4RoutingHelper::PrintRoutingTableAt(Seconds(t), R(i), rt);
        }
    }

    //  Progress: data entering R4 via R2 or via R5 
    // d24.Get(1) = R4's end of R2<->R4, d45.Get(0) = R4's end of R4<->R5
    d24.Get(1)->TraceConnectWithoutContext("PhyRxEnd", MakeBoundCallback(&CountData, &g_viaR2));
    d45.Get(0)->TraceConnectWithoutContext("PhyRxEnd", MakeBoundCallback(&CountData, &g_viaR5));
    Simulator::Schedule(Seconds(2.0), &Progress, 2.0);

    // FlowMonitor
    FlowMonitorHelper flowHelper;
    Ptr<FlowMonitor> monitor = flowHelper.InstallAll();

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "=== Part (b): OLSR, 180 MiB transfer, failures at " << fail1 << " s and "
              << fail2 << " s ===" << std::endl;

    Simulator::Stop(Seconds(stopTime));
    Simulator::Run();

    // Results 
    uint64_t rx = g_sink->GetTotalRx();
    std::cout << "\nBytesReceived = " << rx << " (" << rx / 1048576.0 << " MiB) -> "
              << (rx == g_maxBytes ? "full file received" : "file INCOMPLETE") << std::endl;

    std::cout << "\n--- FlowMonitor summary (TCP flows) ---" << std::endl;
    monitor->CheckForLostPackets();
    auto classifier = DynamicCast<Ipv4FlowClassifier>(flowHelper.GetClassifier());
    for (const auto& [id, s] : monitor->GetFlowStats())
    {
        Ipv4FlowClassifier::FiveTuple t = classifier->FindFlow(id);
        if (t.protocol != 6) // skip OLSR (UDP) control traffic
        {
            continue;
        }
        double duration = (s.timeLastRxPacket - s.timeFirstTxPacket).GetSeconds();
        double thr = duration > 0 ? s.rxBytes * 8.0 / duration / 1e6 : 0;
        double delay = s.rxPackets > 0 ? s.delaySum.GetSeconds() / s.rxPackets * 1000 : 0;

        std::cout << "Flow " << id << ": " << t.sourceAddress << ":" << t.sourcePort << " -> "
                  << t.destinationAddress << ":" << t.destinationPort
                  << (t.destinationPort == port ? "  (TCP data, A->B)" : "  (TCP ACKs, B->A)")
                  << std::endl;
        std::cout << "  Tx packets / bytes  : " << s.txPackets << " / " << s.txBytes << std::endl;
        std::cout << "  Rx packets / bytes  : " << s.rxPackets << " / " << s.rxBytes << std::endl;
        std::cout << "  Lost packets        : " << s.lostPackets << std::endl;
        std::cout << "  Avg end-to-end delay: " << delay << " ms" << std::endl;
        std::cout << "  Throughput          : " << thr << " Mbps (over " << duration << " s)"
                  << std::endl;
    }
    std::cout << "(OLSR routing tables at 16, 28, 40, 58, 74 s written to " << fname.str() << ")"
              << std::endl;

    Simulator::Destroy();
    return 0;
}
