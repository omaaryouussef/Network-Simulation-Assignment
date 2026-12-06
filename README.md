# Starting Point – Ping CSMA LAN

ns-3 version: ns-3.42

Run commands (from ~/ns-allinone-3.42/ns-3.42):
    
    ./ns3 run "scratch/lan-ping" 2>&1 | tee lan-ping-72.txt
    ./ns3 run "scratch/lan-ping --size=96" 2>&1 | tee lan-ping-96.txt

# Part A: Static Routing and File Transfer

Run commands:

    ./ns3 run "scratch/q2c" 2>&1 | tee q2c-64.txt
    ./ns3 run "scratch/q2c --maxMiB=48" 2>&1 | tee q2c-48.txt

# Part B: OLSR Dynamic Routing with Two Link Failures

Run commands:

    ./ns3 run "scratch/part3_olsr" 2>&1 | tee olsr-fail20.txt
    ./ns3 run "scratch/part3_olsr --fail1=24" 2>&1 | tee olsr-fail24.txt

# Part C: OSPF-like Dynamic Routing with Link Failure

Run commands:

    ./ns3 run "scratch/q4_ospf_failure" 2>&1 | tee q4-metric2.txt
    ./ns3 run "scratch/q4_ospf_failure --fastMetric=8 --stopTime=150" 2>&1 | tee q4-metric8.txt

# Part D: ARP and IP Fragmentation Trace Audit

Run commands:

    ./ns3 run "scratch/finalquestion" 2>&1 | tee fq-3000.txt
    ./ns3 run "scratch/finalquestion --size=600" 2>&1 | tee fq-600.txt
