#!/bin/bash
# usage: run_assess.sh <name> <sample.bin> <nseq>
# Makes a private copy of sts/ so runs can go in parallel.
set -e
S=/private/tmp/claude-501/s/368405883143/scratchpad
name=$1; sample=$2; nseq=$3
d=$S/nistrun/$name
rm -rf "$d"; mkdir -p "$d"
cp -R $S/nist/sts "$d/"
cd "$d/sts/experiments"
for t in AlgorithmTesting BBS CCG G-SHA1 LCG MODEXP MS QCG1 QCG2 XOR; do mkdir -p $t; done
sh create-dir-script >/dev/null 2>&1 || true
cd "$d/sts"
# generator 0 (input file), path, 1 = all tests, 0 = keep parameters, nseq bitstreams, 1 = binary
printf '0\n%s\n1\n0\n%s\n1\n' "$sample" "$nseq" | ./assess 1000000 > "$d/assess.stdout" 2>&1
cp experiments/AlgorithmTesting/finalAnalysisReport.txt "$S/reports/$name.finalAnalysisReport.txt"
echo "$name done"
