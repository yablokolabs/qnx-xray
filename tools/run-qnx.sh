#!/bin/bash
# Boot a mkqnximage-built QNX 8.0 x86_64 image under QEMU.
#   - SSH is forwarded to $XRAY_TARGET:$XRAY_PORT (user-mode networking, no bridge or root needed)
#   - the serial console is on a unix socket ($XRAY_VM_DIR/serial.sock) and logged to output/qemu.out
# Without KVM (TCG), QEMU 8.2's "-cpu max" mis-emulates an AVX2 code path and OpenSSL in
# sshd crashes, so AVX2 is hidden from the guest. With KVM, set XRAY_CPU=host.
. "$(dirname "$0")/env.sh"
cd "$XRAY_VM_DIR" || exit 1
accel=()
if [ -w /dev/kvm ]; then accel=(-enable-kvm); : "${XRAY_CPU:=host}"; fi
: "${XRAY_CPU:=max,-avx2}"
rm -f output/qemu.out serial.sock
exec qemu-system-x86_64 "${accel[@]}" -smp "${XRAY_SMP:-2}" -cpu "$XRAY_CPU" -m "${XRAY_RAM:-1G}" \
  -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp:$XRAY_TARGET:$XRAY_PORT-:22 -device virtio-net-pci,netdev=net0 \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -kernel output/ifs.bin -pidfile output/qemu.pid -display none -monitor none \
  -chardev socket,id=s0,path="$XRAY_VM_DIR/serial.sock",server=on,wait=off,logfile=output/qemu.out \
  -serial chardev:s0
