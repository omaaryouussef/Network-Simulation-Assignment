# CSCE 3312 network simulation assignment
 
Everything was run on ns-3.42. Copy a part's `.cc` file into `scratch/` and run its commands from `~/ns-allinone-3.42/ns-3.42`. Each folder has the source, the console output (`.txt`), screenshots, and any routing or trace files.
 
Parts A, B and C set the TCP segment size to 1448 bytes so each 1448-byte `SendSize` write is one segment (ns-3's default of 536 would split it into three packets).
 
## Starting point: ping on a CSMA LAN
 
```
./ns3 run "scratch/lan-ping" 2>&1 | tee lan-ping-72.txt
./ns3 run "scratch/lan-ping --size=96" 2>&1 | tee lan-ping-96.txt
```
 
| Payload | Ethernet frame | First ping | Later pings |
|---|---|---|---|
| 72 B | 118 B | 14.198 ms | 80.2 µs (shown as 0.08 ms) |
| 96 B | 142 B | 14.208 ms | 89.8 µs (shown as 0.089 ms) |
 
The first ping is slow because of ARP. Neither node knows the other's MAC address, and ns-3 waits a random 0 to 10 ms before sending an ARP request: 6 ms at n0, then 8 ms at n1, which has to look up n0 too because ns-3 doesn't learn addresses from incoming requests. After that both caches are filled.
 
Later pings are just transmission plus propagation. The frame crosses two links each way and the switch receives it fully before forwarding, so the RTT is 4 x (11.8 µs to send 118 B at 80 Mbps + 8 µs) = 79.2 µs, plus a 1 µs CSMA backoff at n1. The 96-byte payload adds 24 bytes per frame, 2.4 µs per link, so the RTT rises by 9.6 µs while propagation stays the same. Exact times come from the Ping log lines, since the `rtt min/avg/max` summary rounds to whole milliseconds.
 
## Part A: static routing and file transfer
 
```
./ns3 run "scratch/q2c" 2>&1 | tee q2c-64.txt
./ns3 run "scratch/q2c --maxMiB=48" 2>&1 | tee q2c-48.txt
```
 
![Part A topology](PartA/PartA-Topology.png)
 
PC1 is Host A and PC2 is Host B. The LANs (10.22.1.0/24 and 10.22.6.0/24) are CSMA, 80 Mbps, 8 µs. The core links are point-to-point, 30 Mbps, 4 ms, each on a /30 (10.22.xy.0/30, lower-numbered router = .1). Routing tables are in `q2c-routes.txt`.
 
| | 64 MiB | 48 MiB |
|---|---|---|
| BytesReceived | 67108864 (complete) | 50331648 (complete) |
| Data / ACK packets | 46349 / 23176 | 34763 / 17383 |
| Lost packets | 0 | 0 |
| Avg delay, data / ACKs | 23.7 / 12.1 ms | 23.7 / 12.1 ms |
| Throughput | 29.75 Mbps | 29.69 Mbps |
| Transfer time | 18.69 s | 14.05 s |
 
Each router forwards by destination only. Data goes to Host B, so it follows the LAN B routes along R1-R3-R5-R6; ACKs go to Host A, so they follow the LAN A routes back along R6-R4-R2-R1. The path-evidence table at the end of the output shows data only on R1->R3->R5->R6, ACKs only on R6->R4->R2->R1, and nothing on the other links.
 
There is no loss because TCP's default 128 KB buffers keep only slightly more data in flight than the path holds. The extra waits in R1's queue, where 80 Mbps meets 30 Mbps, which is why data averages 23.7 ms and ACKs 12.1 ms. The two runs are the same apart from size: throughput is capped by the 30 Mbps core in both, and time and packet counts scale by 64/48 = 1.33. Both finish well before 45 s.
 
## Part B: OLSR with two link failures
 
```
./ns3 run "scratch/part3_olsr" 2>&1 | tee olsr-fail20.txt
./ns3 run "scratch/part3_olsr --fail1=24" 2>&1 | tee olsr-fail24.txt
```
 
The routers run OLSR, and R1 and R4 announce their LANs with OLSR HNA messages, so OLSR computes every route. A failure is a 100 % drop on both ends of the link, so the interface stays up and OLSR only notices when HELLOs stop. Routing tables at 16, 28, 40, 58 and 74 s are in the `routes` files.
 
TCP's SYN retry timeout is set to 1 s (RFC 6298) instead of ns-3's 3 s. OLSR needs about 10.5 s to build routes, and with 3 s the retries fall at 4.2, 10.2, 22.2 and 46.2 s, so the connection opened only after the first outage. With 1 s it opens at 16.2 s.
 
| Time | Event | Transfer |
|---|---|---|
| 16.2 s | connection opens | 19.3 Mbps on R1-R2-R4 |
| 20 s | R2<->R4 fails | stalls, resumes on R1-R3-R5-R4 at about 27 s |
| 32 s | R2<->R4 restored | back on R1-R2-R4 at about 38 s, no stall |
| 50 s | R1<->R2 fails | stalls, resumes on R1-R3-R5-R4 at about 57 s |
| 62 s | R1<->R2 restored | back on R1-R2-R4 at about 65 s, no stall |
| 110.3 s | complete | BytesReceived = 188743680 (180 MiB) |
 
R1's route to LAN B in the snapshots goes via R2 at 16 s, R3 at 28 s, R2 at 40 s, R3 at 58 s and R2 at 74 s; R4's route back switches between R2 and R5 the same way.
 
OLSR drops a neighbour only after 6 s without HELLOs, and TCP's retransmission timer has doubled several times by then, so each failure costs about 7 s. After a restore, traffic moves back a few seconds later once HELLOs confirm the link, with no stall since the fallback still works. Throughput is 19.3 Mbps on either path because all core links are 20 Mbps. The 14.3 Mbps FlowMonitor average includes the wait before the connection opened and the two stalls, and the 152 lost data packets and 19 ACKs were dropped on the failed links before OLSR rerouted.
 
With the first failure at 24 s, 17.7 MiB arrive before it instead of 8.6 MiB. The 28 s snapshot still routes through R2 because the link has been down only 4 s, so the table is stale. Traffic resumes on the fallback at about 31.5 s and is back on R1-R2-R4 by 38 s. The file still completes at 110.30 s (vs 110.34 s), since the outage length depends on OLSR's timers, not on when the failure happens.
 
## Part C: OSPF-like routing with a link failure
 
```
./ns3 run "scratch/q4_ospf_failure" 2>&1 | tee q4-metric2.txt
./ns3 run "scratch/q4_ospf_failure --fastMetric=8 --stopTime=150" 2>&1 | tee q4-metric8.txt
```
 
Ideone link: https://ideone.com/kVDV5z
 
ns-3 has no OSPF, so the routers use Ipv4GlobalRouting, which runs Dijkstra on the interface metrics. The R3<->R5 interfaces go down at 18 s and up at 43 s, and the routes are recomputed after each event. The LAN delay isn't given, so it is left at the ns-3 default.
 
| | Fast path R1-R3-R5-R6-R7 | Slow path R1-R2-R4-R7 | Chosen |
|---|---|---|---|
| Fast metric 2 | 4 x 2 = 8 | 3 x 9 = 27 | fast |
| Fast metric 8 | 4 x 8 = 32 | 3 x 9 = 27 | slow |
 
| | Fast metric 2 | Fast metric 8 |
|---|---|---|
| R1's next hop at 14 / 25 / 55 s | R3 / R2 / R3 | R2 at all three |
| BytesReceived | 314572800, complete at 108.2 s | 314572800, complete at 131.8 s |
| Throughput | 24.36 Mbps | 19.95 Mbps |
| Avg delay | 24.6 ms | 38.7 ms |
| Packet loss | 8 data packets (0.004 %) | 0 |
 
With metric 2 the cheaper fast path wins despite having one more hop. When R3<->R5 fails, traffic moves to the slow path at that exact moment and returns at 43 s, because Global Routing recalculates every table at once from a full view of the network. Only the packets on the failed link are lost and there is no stall, unlike OLSR in part B or real OSPF, which first has to detect the failure and flood the change.
 
The fast path gives about 25 Mbps, not 60, because the 128 KB TCP buffer limits throughput to about 128 KB per 42 ms round trip. With metric 8 the slow path is cheaper, so the failure doesn't affect the traffic at all. At 19.3 Mbps the transfer needs until 131.8 s, hence the 150 s stop time, and delay is higher because packets queue at R1 where 100 Mbps meets 20 Mbps.
 
## Part D: ARP and IP fragmentation
 
```
./ns3 run "scratch/finalquestion" 2>&1 | tee fq-3000.txt
./ns3 run "scratch/finalquestion --size=600" 2>&1 | tee fq-600.txt
for f in finalquestion-*.pcap; do tcpdump -nn -v -r "$f" > "${f%.pcap}.txt"; done
```
 
There is one PCAP per link (`1-LanA` at Host A, `2-Core1` at R1, `3-Core2` at R2, `4-LanB` at Host B), a `.tr` ASCII trace, and a tcpdump text version of each PCAP. In both runs Host B receives all 5 datagrams and Host A all 5 echoes.
 
ARP's pending queue is raised from 3 to 10: with the default, R3 held only 3 of the first datagram's 5 fragments while resolving Host B, so the first datagram could not be reassembled. Checksums are switched on so tcpdump doesn't report "bad cksum".
 
Each run has four ARP exchanges, all before the first echo completes: Host A and R1 resolve each other on LAN A, and R3 and Host B on LAN B. After that the addresses are cached.
 
The 3000-byte datagram is 3028 bytes. A fragment carries at most MTU - 20 bytes, rounded down to a multiple of 8: 1376 on Core 1, 880 on Core 2. Below, sizes are IP lengths, `@` is the byte offset, and `+` means MF = 1.
 
| Link (MTU) | Host A to Host B | Echo, Host B to Host A |
|---|---|---|
| LAN A (4000) | 3028 B, whole | 4 fragments |
| Core 1 (1400) | 1396@0+, 1396@1376+, 276@2752 | same 4 fragments, unchanged |
| Core 2 (900) | 900@0+, 516@880+, 900@1376+, 516@2256+, 276@2752 | 900@0+, 900@880+, 900@1760+, 388@2640 |
| LAN B (4000) | same 5 fragments | 3028 B, whole |
 
Going out, R1 cuts the datagram for Core 1 and R2 cuts each 1396-byte fragment again for Core 2, giving five pieces. The 516-byte piece at offset 880 keeps MF set because more data follows; only the last piece has MF = 0. The echo is cut once, by R3, straight to the 900-byte limit, and those four pieces already fit Core 1. Routers never reassemble, only the hosts do. All fragments of a datagram share one IP id (0 to 4 for each host's packets).
 
With 600 bytes the datagram is 628 bytes, below every MTU, so nothing is fragmented: every packet has offset 0 and MF = 0.
 
