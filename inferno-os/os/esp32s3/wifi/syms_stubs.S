/* GERADO por wifi/gensyms.py -- nao editar.
 *
 * Um trampolim windowed->call0 por simbolo externo do blob.
 * Ver o cabecalho de osi_stubs.S para o porque do `entry` e da
 * copia dos argumentos de pilha (16 bytes).
 *
 * Weak: with BLE=1 the BLE baseband blob (libbtbb) defines some of
 * these names for real (coex_pti_print), and its definition wins.
 */

	.section .text.wifisyms, "ax"
	.align 4

/* tabela de enderecos das implementacoes */
.Lsymimpl:
	.word	wifi_printf_net80211	/* net80211_printf */
	.word	wifi_printf_pp	/* pp_printf */
	.word	wifi_printf_phy	/* phy_printf */
	.word	wifi_puts	/* puts */
	.word	wifi_sprintf	/* sprintf */
	.word	wifi_hexstr2bin	/* hexstr2bin */
	.word	wifi_enter_critical	/* phy_enter_critical */
	.word	wifi_exit_critical	/* phy_exit_critical */
	.word	wifi_noop	/* coex_pti_print */
	.word	wifi_stub0	/* mesh_clear_parent_candidate */
	.word	wifi_stub0	/* mesh_get_parent_candidate */
	.word	wifi_stub0	/* mesh_get_parent_monitor_config */
	.word	wifi_stub0	/* mesh_get_rssi_threshold */
	.word	wifi_stub0	/* mesh_set_ie_crypto_config */
	.word	wifi_stub0	/* mesh_set_parent_candidate */
	.word	wifi_stub0	/* mesh_set_parent_monitor_config */
	.word	wifi_stub0	/* mesh_set_rssi_threshold */
	.word	wifi_stub0	/* mt_get_peer_info */
	.word	wifi_stub0	/* ieee80211_init_mesh_assoc_ie */
	.word	wifi_stub0	/* ieee80211_vnd_mesh_quick_get */
	.word	wifi_stub0	/* ieee80211_vnd_mesh_quick_set */
	.word	wifi_stub0	/* ieee80211_vnd_mesh_roots_get */
	.word	wifi_stub0	/* ieee80211_vnd_mesh_roots_set */

	.align 4
	.weak	net80211_printf
net80211_printf:
	entry	a1, 16
	mov	a12, a0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
	l32i	a8, a1, 20
	s32i	a8, a1, 4
	l32i	a8, a1, 24
	s32i	a8, a1, 8
	l32i	a8, a1, 28
	s32i	a8, a1, 12
	l32r	a8, .Lsymimpl+0
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	pp_printf
pp_printf:
	entry	a1, 16
	mov	a12, a0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
	l32i	a8, a1, 20
	s32i	a8, a1, 4
	l32i	a8, a1, 24
	s32i	a8, a1, 8
	l32i	a8, a1, 28
	s32i	a8, a1, 12
	l32r	a8, .Lsymimpl+4
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	phy_printf
phy_printf:
	entry	a1, 16
	mov	a12, a0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
	l32i	a8, a1, 20
	s32i	a8, a1, 4
	l32i	a8, a1, 24
	s32i	a8, a1, 8
	l32i	a8, a1, 28
	s32i	a8, a1, 12
	l32r	a8, .Lsymimpl+8
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	puts
puts:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+12
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	sprintf
sprintf:
	entry	a1, 16
	mov	a12, a0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
	l32i	a8, a1, 20
	s32i	a8, a1, 4
	l32i	a8, a1, 24
	s32i	a8, a1, 8
	l32i	a8, a1, 28
	s32i	a8, a1, 12
	l32r	a8, .Lsymimpl+16
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	hexstr2bin
hexstr2bin:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+20
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	phy_enter_critical
phy_enter_critical:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+24
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	phy_exit_critical
phy_exit_critical:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+28
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	coex_pti_print
coex_pti_print:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+32
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_clear_parent_candidate
mesh_clear_parent_candidate:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+36
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_get_parent_candidate
mesh_get_parent_candidate:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+40
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_get_parent_monitor_config
mesh_get_parent_monitor_config:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+44
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_get_rssi_threshold
mesh_get_rssi_threshold:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+48
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_set_ie_crypto_config
mesh_set_ie_crypto_config:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+52
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_set_parent_candidate
mesh_set_parent_candidate:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+56
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_set_parent_monitor_config
mesh_set_parent_monitor_config:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+60
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mesh_set_rssi_threshold
mesh_set_rssi_threshold:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+64
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	mt_get_peer_info
mt_get_peer_info:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+68
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	ieee80211_init_mesh_assoc_ie
ieee80211_init_mesh_assoc_ie:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+72
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	ieee80211_vnd_mesh_quick_get
ieee80211_vnd_mesh_quick_get:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+76
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	ieee80211_vnd_mesh_quick_set
ieee80211_vnd_mesh_quick_set:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+80
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	ieee80211_vnd_mesh_roots_get
ieee80211_vnd_mesh_roots_get:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+84
	callx0	a8
	mov	a0, a12
	retw.n

	.align 4
	.weak	ieee80211_vnd_mesh_roots_set
ieee80211_vnd_mesh_roots_set:
	entry	a1, 16
	mov	a12, a0
	l32r	a8, .Lsymimpl+88
	callx0	a8
	mov	a0, a12
	retw.n
