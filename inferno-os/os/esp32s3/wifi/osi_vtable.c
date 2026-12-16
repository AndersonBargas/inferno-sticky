/* GERADO por wifi/gen.py -- nao editar.
 *
 * Preenchimento POSICIONAL (a ordem e a do cabecalho do IDF);
 * cada linha tem o indice e o nome para conferir na revisao.
 * Os slots que ainda nao tem implementacao apontam para
 * wstub_N -> osi_stub_null, que loga uma vez por slot. */

#include "u.h"
#include "osi.h"

/* os trampolins de osi_stubs.S */
extern void wstub_1(void);
extern void wstub_2(void);
extern void wstub_3(void);
extern void wstub_4(void);
extern void wstub_5(void);
extern void wstub_6(void);
extern void wstub_7(void);
extern void wstub_8(void);
extern void wstub_9(void);
extern void wstub_10(void);
extern void wstub_11(void);
extern void wstub_12(void);
extern void wstub_13(void);
extern void wstub_14(void);
extern void wstub_15(void);
extern void wstub_16(void);
extern void wstub_17(void);
extern void wstub_18(void);
extern void wstub_19(void);
extern void wstub_20(void);
extern void wstub_21(void);
extern void wstub_22(void);
extern void wstub_23(void);
extern void wstub_24(void);
extern void wstub_25(void);
extern void wstub_26(void);
extern void wstub_27(void);
extern void wstub_28(void);
extern void wstub_29(void);
extern void wstub_30(void);
extern void wstub_31(void);
extern void wstub_32(void);
extern void wstub_33(void);
extern void wstub_34(void);
extern void wstub_35(void);
extern void wstub_36(void);
extern void wstub_37(void);
extern void wstub_38(void);
extern void wstub_39(void);
extern void wstub_40(void);
extern void wstub_41(void);
extern void wstub_42(void);
extern void wstub_43(void);
extern void wstub_44(void);
extern void wstub_45(void);
extern void wstub_46(void);
extern void wstub_47(void);
extern void wstub_48(void);
extern void wstub_49(void);
extern void wstub_50(void);
extern void wstub_51(void);
extern void wstub_52(void);
extern void wstub_53(void);
extern void wstub_54(void);
extern void wstub_55(void);
extern void wstub_56(void);
extern void wstub_57(void);
extern void wstub_58(void);
extern void wstub_59(void);
extern void wstub_60(void);
extern void wstub_61(void);
extern void wstub_62(void);
extern void wstub_63(void);
extern void wstub_64(void);
extern void wstub_65(void);
extern void wstub_66(void);
extern void wstub_67(void);
extern void wstub_68(void);
extern void wstub_69(void);
extern void wstub_70(void);
extern void wstub_71(void);
extern void wstub_72(void);
extern void wstub_73(void);
extern void wstub_74(void);
extern void wstub_75(void);
extern void wstub_76(void);
extern void wstub_77(void);
extern void wstub_78(void);
extern void wstub_79(void);
extern void wstub_80(void);
extern void wstub_81(void);
extern void wstub_82(void);
extern void wstub_83(void);
extern void wstub_84(void);
extern void wstub_85(void);
extern void wstub_86(void);
extern void wstub_87(void);
extern void wstub_88(void);
extern void wstub_89(void);
extern void wstub_90(void);
extern void wstub_91(void);
extern void wstub_92(void);
extern void wstub_93(void);
extern void wstub_94(void);
extern void wstub_95(void);
extern void wstub_96(void);
extern void wstub_97(void);
extern void wstub_98(void);
extern void wstub_99(void);
extern void wstub_100(void);
extern void wstub_101(void);
extern void wstub_102(void);
extern void wstub_103(void);
extern void wstub_104(void);
extern void wstub_105(void);
extern void wstub_106(void);
extern void wstub_107(void);
extern void wstub_108(void);
extern void wstub_109(void);
extern void wstub_110(void);
extern void wstub_111(void);
extern void wstub_112(void);
extern void wstub_113(void);
extern void wstub_114(void);
extern void wstub_115(void);
extern void wstub_116(void);
extern void wstub_117(void);
extern void wstub_118(void);

char *wifi_osi_name[WIFI_OSI_NSLOTS] = {
	[  0] = "_version",
	[  1] = "_env_is_chip",
	[  2] = "_set_intr",
	[  3] = "_clear_intr",
	[  4] = "_set_isr",
	[  5] = "_ints_on",
	[  6] = "_ints_off",
	[  7] = "_is_from_isr",
	[  8] = "_spin_lock_create",
	[  9] = "_spin_lock_delete",
	[ 10] = "_wifi_int_disable",
	[ 11] = "_wifi_int_restore",
	[ 12] = "_task_yield_from_isr",
	[ 13] = "_semphr_create",
	[ 14] = "_semphr_delete",
	[ 15] = "_semphr_take",
	[ 16] = "_semphr_give",
	[ 17] = "_wifi_thread_semphr_get",
	[ 18] = "_mutex_create",
	[ 19] = "_recursive_mutex_create",
	[ 20] = "_mutex_delete",
	[ 21] = "_mutex_lock",
	[ 22] = "_mutex_unlock",
	[ 23] = "_queue_create",
	[ 24] = "_queue_delete",
	[ 25] = "_queue_send",
	[ 26] = "_queue_send_from_isr",
	[ 27] = "_queue_send_to_back",
	[ 28] = "_queue_send_to_front",
	[ 29] = "_queue_recv",
	[ 30] = "_queue_msg_waiting",
	[ 31] = "_event_group_create",
	[ 32] = "_event_group_delete",
	[ 33] = "_event_group_set_bits",
	[ 34] = "_event_group_clear_bits",
	[ 35] = "_event_group_wait_bits",
	[ 36] = "_task_create_pinned_to_core",
	[ 37] = "_task_create",
	[ 38] = "_task_delete",
	[ 39] = "_task_delay",
	[ 40] = "_task_ms_to_tick",
	[ 41] = "_task_get_current_task",
	[ 42] = "_task_get_max_priority",
	[ 43] = "_malloc",
	[ 44] = "_free",
	[ 45] = "_event_post",
	[ 46] = "_get_free_heap_size",
	[ 47] = "_rand",
	[ 48] = "_dport_access_stall_other_cpu_start_wrap",
	[ 49] = "_dport_access_stall_other_cpu_end_wrap",
	[ 50] = "_wifi_apb80m_request",
	[ 51] = "_wifi_apb80m_release",
	[ 52] = "_phy_disable",
	[ 53] = "_phy_enable",
	[ 54] = "_phy_update_country_info",
	[ 55] = "_read_mac",
	[ 56] = "_timer_arm",
	[ 57] = "_timer_disarm",
	[ 58] = "_timer_done",
	[ 59] = "_timer_setfn",
	[ 60] = "_timer_arm_us",
	[ 61] = "_wifi_reset_mac",
	[ 62] = "_wifi_clock_enable",
	[ 63] = "_wifi_clock_disable",
	[ 64] = "_wifi_rtc_enable_iso",
	[ 65] = "_wifi_rtc_disable_iso",
	[ 66] = "_esp_timer_get_time",
	[ 67] = "_nvs_set_i8",
	[ 68] = "_nvs_get_i8",
	[ 69] = "_nvs_set_u8",
	[ 70] = "_nvs_get_u8",
	[ 71] = "_nvs_set_u16",
	[ 72] = "_nvs_get_u16",
	[ 73] = "_nvs_open",
	[ 74] = "_nvs_close",
	[ 75] = "_nvs_commit",
	[ 76] = "_nvs_set_blob",
	[ 77] = "_nvs_get_blob",
	[ 78] = "_nvs_erase_key",
	[ 79] = "_get_random",
	[ 80] = "_get_time",
	[ 81] = "_random",
	[ 82] = "_slowclk_cal_get",
	[ 83] = "_log_write",
	[ 84] = "_log_writev",
	[ 85] = "_log_timestamp",
	[ 86] = "_malloc_internal",
	[ 87] = "_realloc_internal",
	[ 88] = "_calloc_internal",
	[ 89] = "_zalloc_internal",
	[ 90] = "_wifi_malloc",
	[ 91] = "_wifi_realloc",
	[ 92] = "_wifi_calloc",
	[ 93] = "_wifi_zalloc",
	[ 94] = "_wifi_create_queue",
	[ 95] = "_wifi_delete_queue",
	[ 96] = "_coex_init",
	[ 97] = "_coex_deinit",
	[ 98] = "_coex_enable",
	[ 99] = "_coex_disable",
	[100] = "_coex_status_get",
	[101] = "_coex_condition_set",
	[102] = "_coex_wifi_request",
	[103] = "_coex_wifi_release",
	[104] = "_coex_wifi_channel_set",
	[105] = "_coex_event_duration_get",
	[106] = "_coex_pti_get",
	[107] = "_coex_schm_status_bit_clear",
	[108] = "_coex_schm_status_bit_set",
	[109] = "_coex_schm_interval_set",
	[110] = "_coex_schm_interval_get",
	[111] = "_coex_schm_curr_period_get",
	[112] = "_coex_schm_curr_phase_get",
	[113] = "_coex_schm_process_restart",
	[114] = "cb",
	[115] = "cb",
	[116] = "_coex_schm_flexible_period_set",
	[117] = "_coex_schm_flexible_period_get",
	[118] = "_coex_schm_get_phase_by_idx",
	[119] = "_magic",
};

/* quantas vezes cada slot foi chamado (diagnostico) */
uint wifi_osi_calls[WIFI_OSI_NSLOTS];

char *wifi_osi_implname[WIFI_OSI_NSLOTS] = {
	[  0] = nil,
	[  1] = "osi_env_is_chip",
	[  2] = "osi_set_intr",
	[  3] = "osi_clear_intr",
	[  4] = "osi_set_isr",
	[  5] = "osi_ints_on",
	[  6] = "osi_ints_off",
	[  7] = "osi_is_from_isr",
	[  8] = "osi_spin_lock_create",
	[  9] = "osi_spin_lock_delete",
	[ 10] = "osi_wifi_int_disable",
	[ 11] = "osi_wifi_int_restore",
	[ 12] = "osi_task_yield_from_isr",
	[ 13] = "osi_semphr_create",
	[ 14] = "osi_semphr_delete",
	[ 15] = "osi_semphr_take",
	[ 16] = "osi_semphr_give",
	[ 17] = "osi_wifi_thread_semphr_get",
	[ 18] = "osi_mutex_create",
	[ 19] = "osi_recursive_mutex_create",
	[ 20] = "osi_mutex_delete",
	[ 21] = "osi_mutex_lock",
	[ 22] = "osi_mutex_unlock",
	[ 23] = "osi_queue_create",
	[ 24] = "osi_queue_delete",
	[ 25] = "osi_queue_send",
	[ 26] = "osi_queue_send_from_isr",
	[ 27] = "osi_queue_send",
	[ 28] = "osi_queue_send_front",
	[ 29] = "osi_queue_recv",
	[ 30] = "osi_queue_msg_waiting",
	[ 31] = "osi_event_group_create",
	[ 32] = "osi_event_group_delete",
	[ 33] = "osi_event_group_set_bits",
	[ 34] = "osi_event_group_clear_bits",
	[ 35] = "osi_event_group_wait_bits",
	[ 36] = "osi_task_create_pinned",
	[ 37] = "osi_task_create",
	[ 38] = "osi_task_delete",
	[ 39] = "osi_task_delay",
	[ 40] = "osi_task_ms_to_tick",
	[ 41] = "osi_task_get_current",
	[ 42] = "osi_task_get_max_priority",
	[ 43] = "osi_malloc",
	[ 44] = "osi_free",
	[ 45] = "osi_event_post",
	[ 46] = "osi_get_free_heap_size",
	[ 47] = "osi_rand",
	[ 48] = "osi_noop",
	[ 49] = "osi_noop",
	[ 50] = "osi_noop",
	[ 51] = "osi_noop",
	[ 52] = "osi_phy_disable",
	[ 53] = "osi_phy_enable",
	[ 54] = "osi_phy_update_country_info",
	[ 55] = "osi_read_mac",
	[ 56] = "osi_timer_arm",
	[ 57] = "osi_timer_disarm",
	[ 58] = "osi_timer_done",
	[ 59] = "osi_timer_setfn",
	[ 60] = "osi_timer_arm_us",
	[ 61] = "osi_wifi_reset_mac",
	[ 62] = "osi_wifi_clock_enable",
	[ 63] = "osi_wifi_clock_disable",
	[ 64] = "osi_noop",
	[ 65] = "osi_noop",
	[ 66] = "osi_esp_timer_get_time",
	[ 67] = "osi_nvs_set_i8",
	[ 68] = "osi_nvs_get_i8",
	[ 69] = "osi_nvs_set_u8",
	[ 70] = "osi_nvs_get_u8",
	[ 71] = "osi_nvs_set_u16",
	[ 72] = "osi_nvs_get_u16",
	[ 73] = "osi_nvs_open",
	[ 74] = "osi_nvs_close",
	[ 75] = "osi_nvs_commit",
	[ 76] = "osi_nvs_set_blob",
	[ 77] = "osi_nvs_get_blob",
	[ 78] = "osi_nvs_erase_key",
	[ 79] = "osi_get_random",
	[ 80] = "osi_get_time",
	[ 81] = "osi_random",
	[ 82] = "osi_slowclk_cal_get",
	[ 83] = "osi_log_write",
	[ 84] = "osi_log_writev",
	[ 85] = "osi_log_timestamp",
	[ 86] = "osi_malloc_internal",
	[ 87] = "osi_realloc_internal",
	[ 88] = "osi_calloc_internal",
	[ 89] = "osi_zalloc_internal",
	[ 90] = "osi_malloc",
	[ 91] = "osi_realloc",
	[ 92] = "osi_calloc",
	[ 93] = "osi_zalloc",
	[ 94] = "osi_wifi_create_queue",
	[ 95] = "osi_wifi_delete_queue",
	[ 96] = nil,
	[ 97] = nil,
	[ 98] = nil,
	[ 99] = nil,
	[100] = nil,
	[101] = nil,
	[102] = nil,
	[103] = nil,
	[104] = nil,
	[105] = nil,
	[106] = nil,
	[107] = nil,
	[108] = nil,
	[109] = nil,
	[110] = "osi_stub_zero",
	[111] = "osi_stub_zero",
	[112] = nil,
	[113] = nil,
	[114] = nil,
	[115] = nil,
	[116] = nil,
	[117] = "osi_coex_flexible_period_get",
	[118] = nil,
	[119] = nil,
};

wifi_osi_funcs_t g_wifi_osi_funcs = {
	  8,	/* _version */
	wstub_1,	/*   1 _env_is_chip */
	wstub_2,	/*   2 _set_intr */
	wstub_3,	/*   3 _clear_intr */
	wstub_4,	/*   4 _set_isr */
	wstub_5,	/*   5 _ints_on */
	wstub_6,	/*   6 _ints_off */
	wstub_7,	/*   7 _is_from_isr */
	wstub_8,	/*   8 _spin_lock_create */
	wstub_9,	/*   9 _spin_lock_delete */
	wstub_10,	/*  10 _wifi_int_disable */
	wstub_11,	/*  11 _wifi_int_restore */
	wstub_12,	/*  12 _task_yield_from_isr */
	wstub_13,	/*  13 _semphr_create */
	wstub_14,	/*  14 _semphr_delete */
	wstub_15,	/*  15 _semphr_take */
	wstub_16,	/*  16 _semphr_give */
	wstub_17,	/*  17 _wifi_thread_semphr_get */
	wstub_18,	/*  18 _mutex_create */
	wstub_19,	/*  19 _recursive_mutex_create */
	wstub_20,	/*  20 _mutex_delete */
	wstub_21,	/*  21 _mutex_lock */
	wstub_22,	/*  22 _mutex_unlock */
	wstub_23,	/*  23 _queue_create */
	wstub_24,	/*  24 _queue_delete */
	wstub_25,	/*  25 _queue_send */
	wstub_26,	/*  26 _queue_send_from_isr */
	wstub_27,	/*  27 _queue_send_to_back */
	wstub_28,	/*  28 _queue_send_to_front */
	wstub_29,	/*  29 _queue_recv */
	wstub_30,	/*  30 _queue_msg_waiting */
	wstub_31,	/*  31 _event_group_create */
	wstub_32,	/*  32 _event_group_delete */
	wstub_33,	/*  33 _event_group_set_bits */
	wstub_34,	/*  34 _event_group_clear_bits */
	wstub_35,	/*  35 _event_group_wait_bits */
	wstub_36,	/*  36 _task_create_pinned_to_core */
	wstub_37,	/*  37 _task_create */
	wstub_38,	/*  38 _task_delete */
	wstub_39,	/*  39 _task_delay */
	wstub_40,	/*  40 _task_ms_to_tick */
	wstub_41,	/*  41 _task_get_current_task */
	wstub_42,	/*  42 _task_get_max_priority */
	wstub_43,	/*  43 _malloc */
	wstub_44,	/*  44 _free */
	wstub_45,	/*  45 _event_post */
	wstub_46,	/*  46 _get_free_heap_size */
	wstub_47,	/*  47 _rand */
	wstub_48,	/*  48 _dport_access_stall_other_cpu_start_wrap */
	wstub_49,	/*  49 _dport_access_stall_other_cpu_end_wrap */
	wstub_50,	/*  50 _wifi_apb80m_request */
	wstub_51,	/*  51 _wifi_apb80m_release */
	wstub_52,	/*  52 _phy_disable */
	wstub_53,	/*  53 _phy_enable */
	wstub_54,	/*  54 _phy_update_country_info */
	wstub_55,	/*  55 _read_mac */
	wstub_56,	/*  56 _timer_arm */
	wstub_57,	/*  57 _timer_disarm */
	wstub_58,	/*  58 _timer_done */
	wstub_59,	/*  59 _timer_setfn */
	wstub_60,	/*  60 _timer_arm_us */
	wstub_61,	/*  61 _wifi_reset_mac */
	wstub_62,	/*  62 _wifi_clock_enable */
	wstub_63,	/*  63 _wifi_clock_disable */
	wstub_64,	/*  64 _wifi_rtc_enable_iso */
	wstub_65,	/*  65 _wifi_rtc_disable_iso */
	wstub_66,	/*  66 _esp_timer_get_time */
	wstub_67,	/*  67 _nvs_set_i8 */
	wstub_68,	/*  68 _nvs_get_i8 */
	wstub_69,	/*  69 _nvs_set_u8 */
	wstub_70,	/*  70 _nvs_get_u8 */
	wstub_71,	/*  71 _nvs_set_u16 */
	wstub_72,	/*  72 _nvs_get_u16 */
	wstub_73,	/*  73 _nvs_open */
	wstub_74,	/*  74 _nvs_close */
	wstub_75,	/*  75 _nvs_commit */
	wstub_76,	/*  76 _nvs_set_blob */
	wstub_77,	/*  77 _nvs_get_blob */
	wstub_78,	/*  78 _nvs_erase_key */
	wstub_79,	/*  79 _get_random */
	wstub_80,	/*  80 _get_time */
	wstub_81,	/*  81 _random */
	wstub_82,	/*  82 _slowclk_cal_get */
	wstub_83,	/*  83 _log_write */
	wstub_84,	/*  84 _log_writev */
	wstub_85,	/*  85 _log_timestamp */
	wstub_86,	/*  86 _malloc_internal */
	wstub_87,	/*  87 _realloc_internal */
	wstub_88,	/*  88 _calloc_internal */
	wstub_89,	/*  89 _zalloc_internal */
	wstub_90,	/*  90 _wifi_malloc */
	wstub_91,	/*  91 _wifi_realloc */
	wstub_92,	/*  92 _wifi_calloc */
	wstub_93,	/*  93 _wifi_zalloc */
	wstub_94,	/*  94 _wifi_create_queue */
	wstub_95,	/*  95 _wifi_delete_queue */
	wstub_96,	/*  96 _coex_init */
	wstub_97,	/*  97 _coex_deinit */
	wstub_98,	/*  98 _coex_enable */
	wstub_99,	/*  99 _coex_disable */
	wstub_100,	/* 100 _coex_status_get */
	wstub_101,	/* 101 _coex_condition_set */
	wstub_102,	/* 102 _coex_wifi_request */
	wstub_103,	/* 103 _coex_wifi_release */
	wstub_104,	/* 104 _coex_wifi_channel_set */
	wstub_105,	/* 105 _coex_event_duration_get */
	wstub_106,	/* 106 _coex_pti_get */
	wstub_107,	/* 107 _coex_schm_status_bit_clear */
	wstub_108,	/* 108 _coex_schm_status_bit_set */
	wstub_109,	/* 109 _coex_schm_interval_set */
	wstub_110,	/* 110 _coex_schm_interval_get */
	wstub_111,	/* 111 _coex_schm_curr_period_get */
	wstub_112,	/* 112 _coex_schm_curr_phase_get */
	wstub_113,	/* 113 _coex_schm_process_restart */
	wstub_114,	/* 114 cb */
	wstub_115,	/* 115 cb */
	wstub_116,	/* 116 _coex_schm_flexible_period_set */
	wstub_117,	/* 117 _coex_schm_flexible_period_get */
	wstub_118,	/* 118 _coex_schm_get_phase_by_idx */
	0xDEADBEAF,	/* _magic */
};
