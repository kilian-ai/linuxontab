# run by the x86-64 busybox shell: fork, exec, pipes, redirection, traps
i=0; while [ $i -lt 2000 ]; do i=$((i+1)); done; echo "loop $i"
echo hello | tr a-z A-Z | sed 's/L/l/g'
/tmp/b/seq 1 500 | /tmp/b/awk '{s+=$1} END {print "sum", s}'
/tmp/b/seq 1 3000 > /tmp/n; /tmp/b/md5sum /tmp/n; /tmp/b/sort -rn /tmp/n | /tmp/b/head -n 2
/tmp/b/gzip -c /tmp/n | /tmp/b/gzip -dc | /tmp/b/cmp - /tmp/n && echo gzip ok
x=$(/tmp/b/uname -m); echo "machine $x"; (exit 7); echo "status $?"; /tmp/b/sh -c 'kill -9 $$'; echo "killed $?"
trap 'echo trapped' USR1; kill -USR1 $$; echo done
