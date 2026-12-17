/*
 * The supplicant table the blob calls (IDF's `struct wpa_funcs`, v5.5,
 * components/wpa_supplicant/esp_supplicant/src/esp_wifi_driver.h).
 *
 * The blob keeps the table registered by esp_wifi_register_wpa_cb_internal
 * at g_ic+0x1b4 and the RX path reads it without a NULL check (round 19).
 * Every entry is a windowed function that counts its calls.  The STA
 * entries WPA2-PSK needs call the C supplicant in wpa.c (call0: the
 * arguments are already in a2..a7, a12 keeps the blob's return address
 * across the callx0); the rest return a constant: true for the
 * init/deinit ones, -1 for the parsers, 0 otherwise.
 * wpacb_eapol_txcb is the tx-done callback wpa.c registers.
 * Keep the order of the IDF struct.
 */
	.section .text.wpacb, "ax"
	.align	4
.Lwpacnt:
	.word	wpacb_calls
.L_wpa_c_connected:
	.word	wpa_c_connected
.L_wpa_c_disconnected:
	.word	wpa_c_disconnected
.L_wpa_c_in_4way:
	.word	wpa_c_in_4way
.L_wpa_c_parse_ie:
	.word	wpa_c_parse_ie
.L_wpa_c_rx_eapol:
	.word	wpa_c_rx_eapol
.L_wpa_c_sta_connect:
	.word	wpa_c_sta_connect
.L_wpa_c_sta_init:
	.word	wpa_c_sta_init
.L_wpa_c_eapol_txcb:
	.word	wpa_c_eapol_txcb
.L_wpa_c_sae_build:
	.word	wpa_c_sae_build
.L_wpa_c_sae_parse:
	.word	wpa_c_sae_parse
	/* 0 wpa_sta_init -> wpa_c_sta_init */
	.align	4
	.type	wpacb_0, @function
wpacb_0:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 0
	addi	a9, a9, 1
	s32i	a9, a8, 0
	mov	a12, a0
	l32r	a8, .L_wpa_c_sta_init
	callx0	a8
	mov	a0, a12
	retw.n
	.align	4
	.type	wpacb_1, @function
wpacb_1:		/* wpa_sta_deinit -> 1 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 4
	addi	a9, a9, 1
	s32i	a9, a8, 4
	movi	a2, 1
	retw.n
	/* 2 wpa_sta_connect -> wpa_c_sta_connect */
	.align	4
	.type	wpacb_2, @function
wpacb_2:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 8
	addi	a9, a9, 1
	s32i	a9, a8, 8
	mov	a12, a0
	l32r	a8, .L_wpa_c_sta_connect
	callx0	a8
	mov	a0, a12
	retw.n
	/* 3 wpa_sta_connected_cb -> wpa_c_connected */
	.align	4
	.type	wpacb_3, @function
wpacb_3:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 12
	addi	a9, a9, 1
	s32i	a9, a8, 12
	mov	a12, a0
	l32r	a8, .L_wpa_c_connected
	callx0	a8
	mov	a0, a12
	retw.n
	/* 4 wpa_sta_disconnected_cb -> wpa_c_disconnected */
	.align	4
	.type	wpacb_4, @function
wpacb_4:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 16
	addi	a9, a9, 1
	s32i	a9, a8, 16
	mov	a12, a0
	l32r	a8, .L_wpa_c_disconnected
	callx0	a8
	mov	a0, a12
	retw.n
	/* 5 wpa_sta_rx_eapol -> wpa_c_rx_eapol */
	.align	4
	.type	wpacb_5, @function
wpacb_5:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 20
	addi	a9, a9, 1
	s32i	a9, a8, 20
	mov	a12, a0
	l32r	a8, .L_wpa_c_rx_eapol
	callx0	a8
	mov	a0, a12
	retw.n
	/* 6 wpa_sta_in_4way_handshake -> wpa_c_in_4way */
	.align	4
	.type	wpacb_6, @function
wpacb_6:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 24
	addi	a9, a9, 1
	s32i	a9, a8, 24
	mov	a12, a0
	l32r	a8, .L_wpa_c_in_4way
	callx0	a8
	mov	a0, a12
	retw.n
	.align	4
	.type	wpacb_7, @function
wpacb_7:		/* wpa_ap_init -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 28
	addi	a9, a9, 1
	s32i	a9, a8, 28
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_8, @function
wpacb_8:		/* wpa_ap_deinit -> 1 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 32
	addi	a9, a9, 1
	s32i	a9, a8, 32
	movi	a2, 1
	retw.n
	.align	4
	.type	wpacb_9, @function
wpacb_9:		/* wpa_ap_join -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 36
	addi	a9, a9, 1
	s32i	a9, a8, 36
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_10, @function
wpacb_10:		/* wpa_ap_remove -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 40
	addi	a9, a9, 1
	s32i	a9, a8, 40
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_11, @function
wpacb_11:		/* wpa_ap_get_wpa_ie -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 44
	addi	a9, a9, 1
	s32i	a9, a8, 44
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_12, @function
wpacb_12:		/* wpa_ap_rx_eapol -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 48
	addi	a9, a9, 1
	s32i	a9, a8, 48
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_13, @function
wpacb_13:		/* wpa_ap_get_peer_spp_msg -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 52
	addi	a9, a9, 1
	s32i	a9, a8, 52
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_14, @function
wpacb_14:		/* wpa_config_parse_string -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 56
	addi	a9, a9, 1
	s32i	a9, a8, 56
	movi	a2, 0
	retw.n
	/* 15 wpa_parse_wpa_ie -> wpa_c_parse_ie */
	.align	4
	.type	wpacb_15, @function
wpacb_15:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 60
	addi	a9, a9, 1
	s32i	a9, a8, 60
	mov	a12, a0
	l32r	a8, .L_wpa_c_parse_ie
	callx0	a8
	mov	a0, a12
	retw.n
	.align	4
	.type	wpacb_16, @function
wpacb_16:		/* wpa_config_bss -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 64
	addi	a9, a9, 1
	s32i	a9, a8, 64
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_17, @function
wpacb_17:		/* wpa_michael_mic_failure -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 68
	addi	a9, a9, 1
	s32i	a9, a8, 68
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_18, @function
wpacb_18:		/* wpa3_build_sae_msg -> wpa_c_sae_build */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 72
	addi	a9, a9, 1
	s32i	a9, a8, 72
	mov	a12, a0
	l32r	a8, .L_wpa_c_sae_build
	callx0	a8
	mov	a0, a12
	retw.n
	.align	4
	.type	wpacb_19, @function
wpacb_19:		/* wpa3_parse_sae_msg -> wpa_c_sae_parse */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 76
	addi	a9, a9, 1
	s32i	a9, a8, 76
	mov	a12, a0
	l32r	a8, .L_wpa_c_sae_parse
	callx0	a8
	mov	a0, a12
	retw.n
	.align	4
	.type	wpacb_20, @function
wpacb_20:		/* wpa3_hostap_handle_auth -> -1 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 80
	addi	a9, a9, 1
	s32i	a9, a8, 80
	movi	a2, -1
	retw.n
	.align	4
	.type	wpacb_21, @function
wpacb_21:		/* wpa_sta_rx_mgmt -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 84
	addi	a9, a9, 1
	s32i	a9, a8, 84
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_22, @function
wpacb_22:		/* wpa_config_done -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 88
	addi	a9, a9, 1
	s32i	a9, a8, 88
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_23, @function
wpacb_23:		/* owe_build_dhie -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 92
	addi	a9, a9, 1
	s32i	a9, a8, 92
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_24, @function
wpacb_24:		/* owe_process_assoc_resp -> -1 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 96
	addi	a9, a9, 1
	s32i	a9, a8, 96
	movi	a2, -1
	retw.n
	.align	4
	.type	wpacb_25, @function
wpacb_25:		/* wpa_sta_clear_curr_pmksa -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 100
	addi	a9, a9, 1
	s32i	a9, a8, 100
	movi	a2, 0
	retw.n
	.align	4
	.type	wpacb_26, @function
wpacb_26:		/* wpa_config_reload -> 0 */
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 104
	addi	a9, a9, 1
	s32i	a9, a8, 104
	movi	a2, 0
	retw.n
	.globl	wpacb_eapol_txcb
	.align	4
	.type	wpacb_eapol_txcb, @function
wpacb_eapol_txcb:
	entry	a1, 32
	l32r	a8, .Lwpacnt
	l32i	a9, a8, 108
	addi	a9, a9, 1
	s32i	a9, a8, 108
	mov	a12, a0
	l32r	a8, .L_wpa_c_eapol_txcb
	callx0	a8
	mov	a0, a12
	retw.n

	/* the rx callback etherwifi.c registers (esp_wifi_internal_reg_rxcb) */
	.align	4
.L_etherwifi_rx:
	.word	etherwifi_rx
	.globl	wpacb_wifi_rx
	.align	4
	.type	wpacb_wifi_rx, @function
wpacb_wifi_rx:
	entry	a1, 32
	mov	a12, a0
	l32r	a8, .L_etherwifi_rx
	callx0	a8
	mov	a0, a12
	retw.n

	.section .data.wpacb, "aw"
	.align	4
	.globl	wpacb_funcs
wpacb_funcs:
	.word	wpacb_0
	.word	wpacb_1
	.word	wpacb_2
	.word	wpacb_3
	.word	wpacb_4
	.word	wpacb_5
	.word	wpacb_6
	.word	wpacb_7
	.word	wpacb_8
	.word	wpacb_9
	.word	wpacb_10
	.word	wpacb_11
	.word	wpacb_12
	.word	wpacb_13
	.word	wpacb_14
	.word	wpacb_15
	.word	wpacb_16
	.word	wpacb_17
	/*
	 * 18/19, the SAE hooks (wpa.c, sae.c).  Without WIFISAE they stay
	 * NULL, as in an IDF build without CONFIG_WPA3_SAE: the blob then
	 * joins a WPA2/WPA3 transition AP with WPA2-PSK and skips WPA3-only
	 * ones.
	 */
#if defined(WIFISAE) && WIFISAE
	.word	wpacb_18
	.word	wpacb_19
#else
	.word	0	/* wpacb_18 wpa3_build_sae_msg */
	.word	0	/* wpacb_19 wpa3_parse_sae_msg */
#endif
	.word	wpacb_20
	.word	wpacb_21
	.word	wpacb_22
	.word	wpacb_23
	.word	wpacb_24
	.word	wpacb_25
	.word	wpacb_26

	.section .bss.wpacb, "aw"
	.align	4
	.globl	wpacb_calls
wpacb_calls:
	.space	112
