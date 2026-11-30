#!/bin/sh
# Systole - scripted fault-injection run on the QNX target (also used to collect README numbers).
# Run it above the CPU storm's priority so the script itself keeps running during the storm:
#   on -p 25 /data/systole/bin/fault_test.sh
B=/data/systole/bin
C="$B/systolectl"
v() { echo "--- vitalsd ---"; cat /dev/vitals; echo "--- shadowd ---"; cat /dev/vitals_shadow | tail -n 2; }

echo "===== baseline"; $C reset; sleep 5; v

echo "===== asystole"; $C scenario asystole; sleep 7; v; $C scenario normal; sleep 6

echo "===== kill -9 vitalsd"; $C kill vitalsd; sleep 2; $C status | grep -E "process|vitalsd"

echo "===== freeze vitalsd (SIGSTOP)"; $C freeze vitalsd; sleep 2; $C status | grep -E "process|vitalsd"

echo "===== sensor fault 2 s"; $C sensor fault 2000; sleep 1; v; sleep 3

echo "===== CPU storm + ventricular tachycardia"; $C reset; $C load on 14; sleep 2; $C scenario vtach; sleep 10; v
sleep 4; $C scenario normal; sleep 4

echo "===== AI runaway + atrial fibrillation"; $C reset; $C ai runaway on; $C scenario afib; sleep 15; v
$C ai runaway off; $C scenario normal; sleep 3

echo "===== events"; $C events 40
