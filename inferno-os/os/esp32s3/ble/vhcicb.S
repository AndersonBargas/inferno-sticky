/*
 * ble/vhcicb.S -- the two VHCI callbacks as windowed entry points.
 *
 * The controller calls notify_host_send_available() and
 * notify_host_recv(data, len) with callx8, like a vtable slot; these are
 * the same trampoline as ble/btosi_stubs.S (entry, keep the return in
 * a12, callx0 the call0 implementation in ble/ble.c, retw).  Two
 * arguments, nothing on the stack.
 */

	.section .text.btstubs, "ax"
	.align 4
.Lavail:
	.word	bt_vhci_avail
.Lrecv:
	.word	bt_vhci_recv

	.align 4
	.globl	bt_vhci_avail_w
bt_vhci_avail_w:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lavail
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.globl	bt_vhci_recv_w
bt_vhci_recv_w:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lrecv
	callx0	a8
	mov	a0, a12
	retw.n
