#include "ns3/bridge-module.h"
#include "ns3/core-module.h"
#include "ns3/csma-module.h"
#include "ns3/internet-apps-module.h"
#include "ns3/internet-module.h"
#include "ns3/network-module.h"

using namespace ns3;

NS_LOG_COMPONENT_DEFINE("LanPing");

int
main(int argc, char* argv[])
{
    double stopTime = 11.0; // seconds
    uint32_t size = 72;     // ICMP payload bytes

    CommandLine cmd(__FILE__);
    cmd.AddValue("stopTime", "Simulation stop time in seconds", stopTime);
    cmd.AddValue("size", "Ping payload size in bytes", size);
    cmd.Parse(argc, argv);

    // Ping log component, with simulation time on every line
    LogComponentEnable("Ping", LogLevel(LOG_LEVEL_INFO | LOG_PREFIX_TIME | LOG_PREFIX_NODE));

    // Nodes: n0, n1 and a separate switch node
    NodeContainer hosts;
    hosts.Create(2);
    Ptr<Node> sw = CreateObject<Node>();

    // CSMA links: 80 Mbps, 8 us
    CsmaHelper csma;
    csma.SetChannelAttribute("DataRate", DataRateValue(DataRate("80Mbps")));
    csma.SetChannelAttribute("Delay", TimeValue(MicroSeconds(8)));

    NetDeviceContainer hostDevs;
    NetDeviceContainer switchPorts;
    for (uint32_t i = 0; i < hosts.GetN(); ++i)
    {
        NetDeviceContainer link = csma.Install(NodeContainer(hosts.Get(i), sw));
        hostDevs.Add(link.Get(0));
        switchPorts.Add(link.Get(1));
    }

    // Ethernet switch
    BridgeHelper bridge;
    bridge.Install(sw, switchPorts);

    // Internet stack on the end hosts only
    InternetStackHelper stack;
    stack.Install(hosts);

    // n0 = 10.44.7.10, n1 = 10.44.7.20
    Ipv4AddressHelper address;
    address.SetBase("10.44.7.0", "255.255.255.0", "0.0.0.10");
    address.Assign(hostDevs.Get(0));
    address.SetBase("10.44.7.0", "255.255.255.0", "0.0.0.20");
    address.Assign(hostDevs.Get(1));

    // Ping n0 -> n1
    PingHelper ping(Ipv4Address("10.44.7.20"), Ipv4Address("10.44.7.10"));
    ping.SetAttribute("Interval", TimeValue(Seconds(0.8)));
    ping.SetAttribute("Size", UintegerValue(size));
    ping.SetAttribute("Count", UintegerValue(0));
    ping.SetAttribute("VerboseMode", EnumValue(Ping::VERBOSE));

    ApplicationContainer apps = ping.Install(hosts.Get(0));
    apps.Start(Seconds(1.0));
    apps.Stop(Seconds(stopTime));

    Simulator::Stop(Seconds(stopTime));
    Simulator::Run();
    Simulator::Destroy();
    return 0;
}
