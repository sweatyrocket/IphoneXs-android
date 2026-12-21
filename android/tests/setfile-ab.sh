# R11.4 on the phone: stream the rear camera once per candidate set-file
# (t8010_isp.t8020_rear_setfile, read at each firmware start) and save a frame.
T=/data/local/tmp
P=/sys/module/t8010_isp/parameters/t8020_rear_setfile
am force-stop com.android.camera2
stop vendor.camera-provider-a3
for sf in "$@"; do
  if [ "$sf" = none ]; then echo -n > $P; else echo -n "apple/isp-t8020-set-$sf.bin" > $P; fi
  sleep 6  # the ISP powers down 2 s after its last user; then ISP_SYS goes off
  $T/v4l2test /dev/video0 1920 1080 90 $T/ab_$sf.nv12 | grep -E 'fps|saved'
  dmesg | grep -E 'set-file|autofocus' | tail -1 | cut -c15-200
done
echo -n "apple/isp-t8020-set-7521_01.bin" > $P
start vendor.camera-provider-a3
