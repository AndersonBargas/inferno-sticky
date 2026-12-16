/* GERADO por wifi/gen.py -- nao editar.
 *
 * Um trampolim por slot da vtable.  O chamador e o blob, que
 * usa a ABI WINDOWED: `callx8` poe a rotacao em PS.CALLINC e o
 * retorno em a0; quem gira a janela e o `entry` do chamado.
 * Ou seja: um slot da vtable NAO pode ser uma funcao call0 --
 * o `retw` do nosso lado e o `retw` do blob precisam da mesma
 * janela.  Cada trampolim:
 *
 *	entry a1, 16		gira a janela (CALLINC), reserva 16 B
 *	mov  a12, a0		guarda o retorno do blob (a12 e
 *				scratch no nosso lado da janela)
 *	movi a8, N / store	osi_lastslot = N (diagnostico)
 *	l32i/s32i		copia args 7+ de 16(a1) p/ 0(a1)
 *	l32r/callx0 impl	chamada call0 (o kernel e call0)
 *	mov  a0, a12 / retw.n	devolve para a janela do blob
 *
 * A copia dos argumentos de pilha: para o call0 o chamado le os
 * argumentos 7+ em a1 (no entry), e o nosso a1 depois do `entry`
 * esta 16 bytes abaixo do a1 do blob, onde os argumentos
 * estao de verdade (a ABI windowed os poe em 0(a1_chamador) e
 * o chamado os le em `framesize + 0(a1)`).  Sem a copia o 7o
 * argumento sairia 16 bytes acima.  So os slots com mais de
 * 6 argumentos (e os variadicos) pagam a copia.
 */

	.section .text.wifistubs, "ax"
	.align 4

	.globl	wifi_osi_lastslot
.Lslotvar:
	.word	wifi_osi_lastslot
.Lcounts:
	.word	wifi_osi_calls
.Ltracer:
	.word	wifi_trace_slot
.Ltracerout:
	.word	wifi_trace_slot_out

/* tabela de enderecos das implementacoes (literal pool unico).
 * O indice no pool NAO e o indice do slot: `_version` e `_magic`
 * sao campos comuns e nao entram no pool.  Cada trampolim usa
 * o indice do pool, contado apenas nos campos-funcao (o off-by-one
 * aqui despacha o slot N para a implementacao de N+1 -- foi o
 * que o teste WIFI=2 pegou no QEMU). */
	.align 4
.Limpl:
	.word	osi_env_is_chip	/* pool   0 = slot   1 _env_is_chip */
	.word	osi_set_intr	/* pool   1 = slot   2 _set_intr */
	.word	osi_clear_intr	/* pool   2 = slot   3 _clear_intr */
	.word	osi_set_isr	/* pool   3 = slot   4 _set_isr */
	.word	osi_ints_on	/* pool   4 = slot   5 _ints_on */
	.word	osi_ints_off	/* pool   5 = slot   6 _ints_off */
	.word	osi_is_from_isr	/* pool   6 = slot   7 _is_from_isr */
	.word	osi_spin_lock_create	/* pool   7 = slot   8 _spin_lock_create */
	.word	osi_spin_lock_delete	/* pool   8 = slot   9 _spin_lock_delete */
	.word	osi_wifi_int_disable	/* pool   9 = slot  10 _wifi_int_disable */
	.word	osi_wifi_int_restore	/* pool  10 = slot  11 _wifi_int_restore */
	.word	osi_task_yield_from_isr	/* pool  11 = slot  12 _task_yield_from_isr */
	.word	osi_semphr_create	/* pool  12 = slot  13 _semphr_create */
	.word	osi_semphr_delete	/* pool  13 = slot  14 _semphr_delete */
	.word	osi_semphr_take	/* pool  14 = slot  15 _semphr_take */
	.word	osi_semphr_give	/* pool  15 = slot  16 _semphr_give */
	.word	osi_wifi_thread_semphr_get	/* pool  16 = slot  17 _wifi_thread_semphr_get */
	.word	osi_mutex_create	/* pool  17 = slot  18 _mutex_create */
	.word	osi_recursive_mutex_create	/* pool  18 = slot  19 _recursive_mutex_create */
	.word	osi_mutex_delete	/* pool  19 = slot  20 _mutex_delete */
	.word	osi_mutex_lock	/* pool  20 = slot  21 _mutex_lock */
	.word	osi_mutex_unlock	/* pool  21 = slot  22 _mutex_unlock */
	.word	osi_queue_create	/* pool  22 = slot  23 _queue_create */
	.word	osi_queue_delete	/* pool  23 = slot  24 _queue_delete */
	.word	osi_queue_send	/* pool  24 = slot  25 _queue_send */
	.word	osi_queue_send_from_isr	/* pool  25 = slot  26 _queue_send_from_isr */
	.word	osi_queue_send	/* pool  26 = slot  27 _queue_send_to_back */
	.word	osi_queue_send_front	/* pool  27 = slot  28 _queue_send_to_front */
	.word	osi_queue_recv	/* pool  28 = slot  29 _queue_recv */
	.word	osi_queue_msg_waiting	/* pool  29 = slot  30 _queue_msg_waiting */
	.word	osi_event_group_create	/* pool  30 = slot  31 _event_group_create */
	.word	osi_event_group_delete	/* pool  31 = slot  32 _event_group_delete */
	.word	osi_event_group_set_bits	/* pool  32 = slot  33 _event_group_set_bits */
	.word	osi_event_group_clear_bits	/* pool  33 = slot  34 _event_group_clear_bits */
	.word	osi_event_group_wait_bits	/* pool  34 = slot  35 _event_group_wait_bits */
	.word	osi_task_create_pinned	/* pool  35 = slot  36 _task_create_pinned_to_core */
	.word	osi_task_create	/* pool  36 = slot  37 _task_create */
	.word	osi_task_delete	/* pool  37 = slot  38 _task_delete */
	.word	osi_task_delay	/* pool  38 = slot  39 _task_delay */
	.word	osi_task_ms_to_tick	/* pool  39 = slot  40 _task_ms_to_tick */
	.word	osi_task_get_current	/* pool  40 = slot  41 _task_get_current_task */
	.word	osi_task_get_max_priority	/* pool  41 = slot  42 _task_get_max_priority */
	.word	osi_malloc	/* pool  42 = slot  43 _malloc */
	.word	osi_free	/* pool  43 = slot  44 _free */
	.word	osi_event_post	/* pool  44 = slot  45 _event_post */
	.word	osi_get_free_heap_size	/* pool  45 = slot  46 _get_free_heap_size */
	.word	osi_rand	/* pool  46 = slot  47 _rand */
	.word	osi_noop	/* pool  47 = slot  48 _dport_access_stall_other_cpu_start_wrap */
	.word	osi_noop	/* pool  48 = slot  49 _dport_access_stall_other_cpu_end_wrap */
	.word	osi_noop	/* pool  49 = slot  50 _wifi_apb80m_request */
	.word	osi_noop	/* pool  50 = slot  51 _wifi_apb80m_release */
	.word	osi_phy_disable	/* pool  51 = slot  52 _phy_disable */
	.word	osi_phy_enable	/* pool  52 = slot  53 _phy_enable */
	.word	osi_phy_update_country_info	/* pool  53 = slot  54 _phy_update_country_info */
	.word	osi_read_mac	/* pool  54 = slot  55 _read_mac */
	.word	osi_timer_arm	/* pool  55 = slot  56 _timer_arm */
	.word	osi_timer_disarm	/* pool  56 = slot  57 _timer_disarm */
	.word	osi_timer_done	/* pool  57 = slot  58 _timer_done */
	.word	osi_timer_setfn	/* pool  58 = slot  59 _timer_setfn */
	.word	osi_timer_arm_us	/* pool  59 = slot  60 _timer_arm_us */
	.word	osi_wifi_reset_mac	/* pool  60 = slot  61 _wifi_reset_mac */
	.word	osi_wifi_clock_enable	/* pool  61 = slot  62 _wifi_clock_enable */
	.word	osi_wifi_clock_disable	/* pool  62 = slot  63 _wifi_clock_disable */
	.word	osi_noop	/* pool  63 = slot  64 _wifi_rtc_enable_iso */
	.word	osi_noop	/* pool  64 = slot  65 _wifi_rtc_disable_iso */
	.word	osi_esp_timer_get_time	/* pool  65 = slot  66 _esp_timer_get_time */
	.word	osi_nvs_set_i8	/* pool  66 = slot  67 _nvs_set_i8 */
	.word	osi_nvs_get_i8	/* pool  67 = slot  68 _nvs_get_i8 */
	.word	osi_nvs_set_u8	/* pool  68 = slot  69 _nvs_set_u8 */
	.word	osi_nvs_get_u8	/* pool  69 = slot  70 _nvs_get_u8 */
	.word	osi_nvs_set_u16	/* pool  70 = slot  71 _nvs_set_u16 */
	.word	osi_nvs_get_u16	/* pool  71 = slot  72 _nvs_get_u16 */
	.word	osi_nvs_open	/* pool  72 = slot  73 _nvs_open */
	.word	osi_nvs_close	/* pool  73 = slot  74 _nvs_close */
	.word	osi_nvs_commit	/* pool  74 = slot  75 _nvs_commit */
	.word	osi_nvs_set_blob	/* pool  75 = slot  76 _nvs_set_blob */
	.word	osi_nvs_get_blob	/* pool  76 = slot  77 _nvs_get_blob */
	.word	osi_nvs_erase_key	/* pool  77 = slot  78 _nvs_erase_key */
	.word	osi_get_random	/* pool  78 = slot  79 _get_random */
	.word	osi_get_time	/* pool  79 = slot  80 _get_time */
	.word	osi_random	/* pool  80 = slot  81 _random */
	.word	osi_slowclk_cal_get	/* pool  81 = slot  82 _slowclk_cal_get */
	.word	osi_log_write	/* pool  82 = slot  83 _log_write */
	.word	osi_log_writev	/* pool  83 = slot  84 _log_writev */
	.word	osi_log_timestamp	/* pool  84 = slot  85 _log_timestamp */
	.word	osi_malloc_internal	/* pool  85 = slot  86 _malloc_internal */
	.word	osi_realloc_internal	/* pool  86 = slot  87 _realloc_internal */
	.word	osi_calloc_internal	/* pool  87 = slot  88 _calloc_internal */
	.word	osi_zalloc_internal	/* pool  88 = slot  89 _zalloc_internal */
	.word	osi_malloc	/* pool  89 = slot  90 _wifi_malloc */
	.word	osi_realloc	/* pool  90 = slot  91 _wifi_realloc */
	.word	osi_calloc	/* pool  91 = slot  92 _wifi_calloc */
	.word	osi_zalloc	/* pool  92 = slot  93 _wifi_zalloc */
	.word	osi_wifi_create_queue	/* pool  93 = slot  94 _wifi_create_queue */
	.word	osi_wifi_delete_queue	/* pool  94 = slot  95 _wifi_delete_queue */
	.word	osi_stub_null	/* pool  95 = slot  96 _coex_init */
	.word	osi_stub_null	/* pool  96 = slot  97 _coex_deinit */
	.word	osi_stub_null	/* pool  97 = slot  98 _coex_enable */
	.word	osi_stub_null	/* pool  98 = slot  99 _coex_disable */
	.word	osi_stub_null	/* pool  99 = slot 100 _coex_status_get */
	.word	osi_stub_null	/* pool 100 = slot 101 _coex_condition_set */
	.word	osi_stub_null	/* pool 101 = slot 102 _coex_wifi_request */
	.word	osi_stub_null	/* pool 102 = slot 103 _coex_wifi_release */
	.word	osi_stub_null	/* pool 103 = slot 104 _coex_wifi_channel_set */
	.word	osi_stub_null	/* pool 104 = slot 105 _coex_event_duration_get */
	.word	osi_stub_null	/* pool 105 = slot 106 _coex_pti_get */
	.word	osi_stub_null	/* pool 106 = slot 107 _coex_schm_status_bit_clear */
	.word	osi_stub_null	/* pool 107 = slot 108 _coex_schm_status_bit_set */
	.word	osi_stub_null	/* pool 108 = slot 109 _coex_schm_interval_set */
	.word	osi_stub_zero	/* pool 109 = slot 110 _coex_schm_interval_get */
	.word	osi_stub_zero	/* pool 110 = slot 111 _coex_schm_curr_period_get */
	.word	osi_stub_null	/* pool 111 = slot 112 _coex_schm_curr_phase_get */
	.word	osi_stub_null	/* pool 112 = slot 113 _coex_schm_process_restart */
	.word	osi_stub_null	/* pool 113 = slot 114 cb */
	.word	osi_stub_null	/* pool 114 = slot 115 cb */
	.word	osi_stub_null	/* pool 115 = slot 116 _coex_schm_flexible_period_set */
	.word	osi_coex_flexible_period_get	/* pool 116 = slot 117 _coex_schm_flexible_period_get */
	.word	osi_stub_null	/* pool 117 = slot 118 _coex_schm_get_phase_by_idx */

	.align 4
	.globl	wstub_1
wstub_1:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 1
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 4
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+0
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_2
wstub_2:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 2
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 8
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+4
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_3
wstub_3:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 3
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 12
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+8
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_4
wstub_4:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 4
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 16
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+12
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_5
wstub_5:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 5
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 20
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+16
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_6
wstub_6:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 6
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 24
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+20
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_7
wstub_7:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 7
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 28
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+24
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_8
wstub_8:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 8
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 32
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+28
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_9
wstub_9:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 9
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 36
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+32
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_10
wstub_10:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 10
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 40
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+36
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_11
wstub_11:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 11
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 44
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+40
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_12
wstub_12:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 12
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 48
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+44
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_13
wstub_13:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 13
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 52
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+48
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_14
wstub_14:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 14
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 56
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+52
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_15
wstub_15:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 15
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 60
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+56
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_16
wstub_16:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 16
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 64
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+60
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_17
wstub_17:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 17
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 68
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+64
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_18
wstub_18:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 18
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 72
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+68
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_19
wstub_19:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 19
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 76
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+72
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_20
wstub_20:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 20
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 80
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+76
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_21
wstub_21:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 21
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 84
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+80
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_22
wstub_22:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 22
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 88
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+84
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_23
wstub_23:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 23
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 92
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+88
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_24
wstub_24:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 24
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 96
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+92
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_25
wstub_25:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 25
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 100
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+96
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_26
wstub_26:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 26
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 104
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+100
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_27
wstub_27:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 27
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 108
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+104
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_28
wstub_28:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 28
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 112
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+108
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_29
wstub_29:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 29
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 116
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+112
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_30
wstub_30:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 30
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 120
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+116
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_31
wstub_31:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 31
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 124
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+120
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_32
wstub_32:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 32
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 128
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+124
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_33
wstub_33:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 33
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 132
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+128
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_34
wstub_34:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 34
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 136
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+132
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_35
wstub_35:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 35
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 140
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+136
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_36
wstub_36:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 36
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 144
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+140
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_37
wstub_37:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 37
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 148
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+144
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_38
wstub_38:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 38
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 152
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+148
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_39
wstub_39:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 39
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 156
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+152
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_40
wstub_40:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 40
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 160
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+156
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_41
wstub_41:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 41
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 164
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+160
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_42
wstub_42:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 42
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 168
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+164
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_43
wstub_43:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 43
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 172
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+168
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_44
wstub_44:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 44
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 176
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+172
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_45
wstub_45:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 45
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 180
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+176
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_46
wstub_46:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 46
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 184
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+180
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_47
wstub_47:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 47
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 188
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+184
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_48
wstub_48:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 48
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 192
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+188
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_49
wstub_49:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 49
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 196
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+192
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_50
wstub_50:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 50
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 200
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+196
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_51
wstub_51:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 51
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 204
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+200
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_52
wstub_52:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 52
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 208
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+204
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_53
wstub_53:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 53
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 212
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+208
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_54
wstub_54:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 54
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 216
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+212
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_55
wstub_55:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 55
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 220
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+216
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_56
wstub_56:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 56
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 224
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+220
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_57
wstub_57:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 57
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 228
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+224
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_58
wstub_58:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 58
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 232
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+228
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_59
wstub_59:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 59
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 236
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+232
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_60
wstub_60:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 60
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 240
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+236
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_61
wstub_61:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 61
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 244
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+240
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_62
wstub_62:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 62
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 248
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+244
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_63
wstub_63:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 63
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 252
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+248
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_64
wstub_64:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 64
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 256
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+252
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_65
wstub_65:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 65
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 260
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+256
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_66
wstub_66:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 66
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 264
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+260
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_67
wstub_67:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 67
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 268
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+264
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_68
wstub_68:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 68
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 272
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+268
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_69
wstub_69:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 69
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 276
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+272
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_70
wstub_70:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 70
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 280
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+276
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_71
wstub_71:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 71
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 284
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+280
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_72
wstub_72:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 72
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 288
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+284
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_73
wstub_73:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 73
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 292
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+288
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_74
wstub_74:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 74
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 296
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+292
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_75
wstub_75:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 75
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 300
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+296
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_76
wstub_76:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 76
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 304
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+300
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_77
wstub_77:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 77
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 308
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+304
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_78
wstub_78:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 78
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 312
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+308
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_79
wstub_79:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 79
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 316
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+312
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_80
wstub_80:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 80
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 320
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+316
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_81
wstub_81:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 81
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 324
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+320
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_82
wstub_82:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 82
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 328
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+324
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_83
wstub_83:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 83
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 332
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
	l32i	a8, a1, 16
	s32i	a8, a1, 0
	l32i	a8, a1, 20
	s32i	a8, a1, 4
	l32i	a8, a1, 24
	s32i	a8, a1, 8
	l32i	a8, a1, 28
	s32i	a8, a1, 12
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+328
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_84
wstub_84:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 84
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 336
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+332
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_85
wstub_85:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 85
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 340
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+336
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_86
wstub_86:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 86
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 344
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+340
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_87
wstub_87:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 87
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 348
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+344
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_88
wstub_88:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 88
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 352
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+348
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_89
wstub_89:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 89
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 356
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+352
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_90
wstub_90:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 90
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 360
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+356
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_91
wstub_91:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 91
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 364
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+360
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_92
wstub_92:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 92
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 368
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+364
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_93
wstub_93:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 93
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 372
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+368
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_94
wstub_94:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 94
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 376
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+372
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_95
wstub_95:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 95
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 380
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+376
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_96
wstub_96:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 96
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 384
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+380
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_97
wstub_97:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 97
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 388
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+384
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_98
wstub_98:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 98
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 392
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+388
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_99
wstub_99:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 99
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 396
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+392
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_100
wstub_100:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 100
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 400
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+396
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_101
wstub_101:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 101
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 404
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+400
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_102
wstub_102:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 102
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 408
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+404
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_103
wstub_103:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 103
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 412
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+408
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_104
wstub_104:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 104
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 416
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+412
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_105
wstub_105:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 105
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 420
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+416
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_106
wstub_106:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 106
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 424
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+420
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_107
wstub_107:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 107
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 428
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+424
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_108
wstub_108:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 108
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 432
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+428
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_109
wstub_109:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 109
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 436
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+432
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_110
wstub_110:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 110
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 440
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+436
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_111
wstub_111:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 111
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 444
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+440
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_112
wstub_112:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 112
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 448
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+444
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_113
wstub_113:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 113
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 452
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+448
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_114
wstub_114:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 114
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 456
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+452
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_115
wstub_115:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 115
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 460
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+456
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_116
wstub_116:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 116
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 464
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+460
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_117
wstub_117:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 117
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 468
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+464
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n

	.align 4
	.globl	wstub_118
wstub_118:
	entry	a1, 16
	mov	a12, a0
	movi	a8, 118
	l32r	a9, .Lslotvar
	s32i	a8, a9, 0
	l32r	a9, .Lcounts
	addi	a10, a9, 472
	l32i	a8, a10, 0
	addi	a8, a8, 1
	s32i	a8, a10, 0
#ifdef WIFITRACE
	/* traco de boot (ate o scheduler existir): entrada do slot */
	/* + RA do blob, para achar o ponto exato. */
	l32r	a8, .Ltracer
	callx0	a8
#endif
	l32r	a8, .Limpl+468
	callx0	a8
#ifdef WIFITRACE
	l32r	a8, .Ltracerout
	callx0	a8
#endif
	mov	a0, a12
	retw.n
