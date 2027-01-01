# Translation cache checks. Run in the guest: K=kx86 P=<dir with cprog1, cprog2> sh cache.sh
# Whatever happens to the cache, output must be what it is without one.
D=/tmp/cachetest.$$; mkdir -p $D; cd $D; n=0; bad=0
ok() { n=$((n + 1)); if [ "$1" != 0 ]; then bad=$((bad + 1)); echo "FAILED: $2"; fi; }
run() { KX86_LOG=1 KX86_CACHE=$D/c $K "$@" > out 2> err; }
same() { run ./p $3; cmp -s out $1; ok $? "$2: output"; }
saw() { grep -q "$1" err; ok $? "$2"; }
f() { for F in $D/c/p-*; do :; done; }
fresh() { rm -rf c; run ./p; run ./p; f; cp $F good; }
cp $P/cprog1 p; KX86_CACHE=0 $K ./p > r1; KX86_CACHE=0 $K ./p t > t1; cp $P/cprog2 p; KX86_CACHE=0 $K ./p > r2; cp $P/cprog1 p
cmp -s r1 r2; [ $? = 1 ]; ok $? "the two programs differ"
same r1 cold; saw ': 0 regions in' "starts empty"; f; [ -s $F ]; ok $? "file written"
same r1 warm; saw 'kx86.*: [1-9][0-9]* regions in' "file used"; saw ' 0 saved' "nothing new to save"
same t1 threads t; same t1 "threads, warm" t; same r1 "after threads"
# a different program at the same path, then the first again
cp $P/cprog2 p; same r2 "replaced program"; same r2 "replaced program, warm"; cp $P/cprog1 p; same r1 "first program back"
# cut off, at the header, in the tables and in a body
for s in 0 7 31 32 50 71 300 5000 20000 60000; do fresh; dd if=good of=$F bs=1 count=$s 2>/dev/null; if [ $s = 0 ]; then : > $F; fi; same r1 "cut at $s"; same r1 "cut at $s, again"; done
# damaged bytes
fresh; for s in 0 9 17 33 40 48 57 70 80 120 400 2000 9000 30000 70000 90000; do cp good $F; printf '\377\001\377\001\377\001\377' | dd of=$F bs=1 seek=$s conv=notrunc 2>/dev/null; same r1 "damage at $s"; same r1 "damage at $s, again"; done
cp good $F; dd if=/dev/urandom of=$F bs=1000 seek=3 count=40 conv=notrunc 2>/dev/null; same r1 "random damage"
dd if=/dev/urandom of=$F bs=1000 count=90 2>/dev/null; same r1 "random file"
# files that must not be trusted
cp good $F; chmod 666 $F; same r1 "writable by others"; saw 'not used' "writable by others is refused"; chmod 600 $F
mv $F away; ln -s $D/away $F; same r1 "symlink"; grep -q 'regions in [0-9]' err; [ $? != 0 ]; ok $? "symlink is not followed"; rm -f $F
mkdir $F; same r1 "directory in its place"; rmdir $F
: > notdir; KX86_CACHE=$D/notdir $K ./p > out 2> err; cmp -s out r1; ok $? "cache path is a file"
KX86_CACHE=/proc/nowhere $K ./p > out 2> err; cmp -s out r1; ok $? "cannot create"
# several at once on a cold file
rm -rf c; for k in 1 2 3 4 5 6; do KX86_CACHE=$D/c $K ./p > o$k 2>&1 & done; wait; for k in 1 2 3 4 5 6; do cmp -s o$k r1; ok $? "parallel $k"; done; same r1 "after parallel"; saw ' 0 saved' "parallel runs saved everything"
# Only with KILL=1: SIGKILL to a busy process can hang this kernel, with any program.
if [ -n "$KILL" ]; then
killed=0; for k in 2 4 6 8 10 12 14 16 18 20 22 25; do rm -rf c; KX86_HOT=20 KX86_CACHE=$D/c $K ./p > /dev/null 2>&1 & p=$!; usleep ${k}000; kill -9 $p 2>/dev/null && killed=$((killed + 1)); wait $p 2>/dev/null; same r1 "after kill $k"; same r1 "after kill $k, warm"; done
[ $killed -ge 3 ]; ok $? "kills landed ($killed)"
fi
# optimized regions at once, and no cache at all
rm -rf c; export KX86_HOT=2 KX86_HEAT=1; same r1 "hot"; same r1 "hot, warm"; same t1 "hot threads" t; unset KX86_HOT KX86_HEAT
rm -rf c; KX86_CACHE=0 $K ./p > out; cmp -s out r1; ok $? "disabled"; [ ! -e c ]; ok $? "disabled writes nothing"
cd /; rm -rf $D; echo "cache: $n checks, $bad bad"
