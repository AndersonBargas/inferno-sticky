/* GERADO por wifi/gen.py a partir de
 * esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h
 * (alvo ESP32-S3).  Nao editar: rode `make wifi-gen`. */
#ifndef _WIFI_OSI_H_
#define _WIFI_OSI_H_

/* Precisa de <u.h> antes (tipos e va_list do Inferno). */

#define WIFI_OSI_VERSION	0x00000008
#define WIFI_OSI_MAGIC		0xDEADBEAF
#define WIFI_OSI_NSLOTS		120

typedef struct wifi_osi_funcs_t {
	int              _version;                          /*   0 */
	int (*_env_is_chip)(void);                                               /*   1 */
	void (*_set_intr)(int cpu_no, uint intr_source, uint intr_num, int intr_prio); /*   2 */
	void (*_clear_intr)(uint intr_source, uint intr_num);                    /*   3 */
	void (*_set_isr)(int n, void *f, void *arg);                             /*   4 */
	void (*_ints_on)(uint mask);                                             /*   5 */
	void (*_ints_off)(uint mask);                                            /*   6 */
	int (*_is_from_isr)(void);                                               /*   7 */
	void * (*_spin_lock_create)(void);                                       /*   8 */
	void (*_spin_lock_delete)(void *lock);                                   /*   9 */
	uint (*_wifi_int_disable)(void *wifi_int_mux);                           /*  10 */
	void (*_wifi_int_restore)(void *wifi_int_mux, uint tmp);                 /*  11 */
	void (*_task_yield_from_isr)(void);                                      /*  12 */
	void * (*_semphr_create)(uint max, uint init);                           /*  13 */
	void (*_semphr_delete)(void *semphr);                                    /*  14 */
	int (*_semphr_take)(void *semphr, uint block_time_tick);                 /*  15 */
	int (*_semphr_give)(void *semphr);                                       /*  16 */
	void * (*_wifi_thread_semphr_get)(void);                                 /*  17 */
	void * (*_mutex_create)(void);                                           /*  18 */
	void * (*_recursive_mutex_create)(void);                                 /*  19 */
	void (*_mutex_delete)(void *mutex);                                      /*  20 */
	int (*_mutex_lock)(void *mutex);                                         /*  21 */
	int (*_mutex_unlock)(void *mutex);                                       /*  22 */
	void * (*_queue_create)(uint queue_len, uint item_size);                 /*  23 */
	void (*_queue_delete)(void *queue);                                      /*  24 */
	int (*_queue_send)(void *queue, void *item, uint block_time_tick);       /*  25 */
	int (*_queue_send_from_isr)(void *queue, void *item, void *hptw);        /*  26 */
	int (*_queue_send_to_back)(void *queue, void *item, uint block_time_tick); /*  27 */
	int (*_queue_send_to_front)(void *queue, void *item, uint block_time_tick); /*  28 */
	int (*_queue_recv)(void *queue, void *item, uint block_time_tick);       /*  29 */
	uint (*_queue_msg_waiting)(void *queue);                                 /*  30 */
	void * (*_event_group_create)(void);                                     /*  31 */
	void (*_event_group_delete)(void *event);                                /*  32 */
	uint (*_event_group_set_bits)(void *event, uint bits);                   /*  33 */
	uint (*_event_group_clear_bits)(void *event, uint bits);                 /*  34 */
	uint (*_event_group_wait_bits)(void *event, uint bits_to_wait_for, int clear_on_exit, int wait_for_all_bits, uint block_time_tick); /*  35 */
	int (*_task_create_pinned_to_core)(void *task_func, const char *name, uint stack_depth, void *param, uint prio, void *task_handle, uint core_id); /*  36 */
	int (*_task_create)(void *task_func, const char *name, uint stack_depth, void *param, uint prio, void *task_handle); /*  37 */
	void (*_task_delete)(void *task_handle);                                 /*  38 */
	void (*_task_delay)(uint tick);                                          /*  39 */
	int (*_task_ms_to_tick)(uint ms);                                        /*  40 */
	void * (*_task_get_current_task)(void);                                  /*  41 */
	int (*_task_get_max_priority)(void);                                     /*  42 */
	void * (*_malloc)(ulong size);                                           /*  43 */
	void (*_free)(void *p);                                                  /*  44 */
	int (*_event_post)(const char* event_base, int event_id, void* event_data, ulong event_data_size, uint ticks_to_wait); /*  45 */
	uint (*_get_free_heap_size)(void);                                       /*  46 */
	uint (*_rand)(void);                                                     /*  47 */
	void (*_dport_access_stall_other_cpu_start_wrap)(void);                  /*  48 */
	void (*_dport_access_stall_other_cpu_end_wrap)(void);                    /*  49 */
	void (*_wifi_apb80m_request)(void);                                      /*  50 */
	void (*_wifi_apb80m_release)(void);                                      /*  51 */
	void (*_phy_disable)(void);                                              /*  52 */
	void (*_phy_enable)(void);                                               /*  53 */
	int (*_phy_update_country_info)(const char* country);                    /*  54 */
	int (*_read_mac)(uchar* mac, unsigned int type);                         /*  55 */
	void (*_timer_arm)(void *timer, uint tmout, int repeat);                 /*  56 */
	void (*_timer_disarm)(void *timer);                                      /*  57 */
	void (*_timer_done)(void *ptimer);                                       /*  58 */
	void (*_timer_setfn)(void *ptimer, void *pfunction, void *parg);         /*  59 */
	void (*_timer_arm_us)(void *ptimer, uint us, int repeat);                /*  60 */
	void (*_wifi_reset_mac)(void);                                           /*  61 */
	void (*_wifi_clock_enable)(void);                                        /*  62 */
	void (*_wifi_clock_disable)(void);                                       /*  63 */
	void (*_wifi_rtc_enable_iso)(void);                                      /*  64 */
	void (*_wifi_rtc_disable_iso)(void);                                     /*  65 */
	vlong (*_esp_timer_get_time)(void);                                      /*  66 */
	int (*_nvs_set_i8)(uint handle, const char* key, char value);            /*  67 */
	int (*_nvs_get_i8)(uint handle, const char* key, char* out_value);       /*  68 */
	int (*_nvs_set_u8)(uint handle, const char* key, uchar value);           /*  69 */
	int (*_nvs_get_u8)(uint handle, const char* key, uchar* out_value);      /*  70 */
	int (*_nvs_set_u16)(uint handle, const char* key, ushort value);         /*  71 */
	int (*_nvs_get_u16)(uint handle, const char* key, ushort* out_value);    /*  72 */
	int (*_nvs_open)(const char* name, unsigned int open_mode, uint *out_handle); /*  73 */
	void (*_nvs_close)(uint handle);                                         /*  74 */
	int (*_nvs_commit)(uint handle);                                         /*  75 */
	int (*_nvs_set_blob)(uint handle, const char* key, const void* value, ulong length); /*  76 */
	int (*_nvs_get_blob)(uint handle, const char* key, void* out_value, ulong* length); /*  77 */
	int (*_nvs_erase_key)(uint handle, const char* key);                     /*  78 */
	int (*_get_random)(uchar *buf, ulong len);                               /*  79 */
	int (*_get_time)(void *t);                                               /*  80 */
	unsigned long (*_random)(void);                                          /*  81 */
	uint (*_slowclk_cal_get)(void);                                          /*  82 */
	void (*_log_write)(unsigned int level, const char* tag, const char* format, ...); /*  83 */
	void (*_log_writev)(unsigned int level, const char* tag, const char* format, va_list args); /*  84 */
	uint (*_log_timestamp)(void);                                            /*  85 */
	void * (*_malloc_internal)(ulong size);                                  /*  86 */
	void * (*_realloc_internal)(void *ptr, ulong size);                      /*  87 */
	void * (*_calloc_internal)(ulong n, ulong size);                         /*  88 */
	void * (*_zalloc_internal)(ulong size);                                  /*  89 */
	void * (*_wifi_malloc)(ulong size);                                      /*  90 */
	void * (*_wifi_realloc)(void *ptr, ulong size);                          /*  91 */
	void * (*_wifi_calloc)(ulong n, ulong size);                             /*  92 */
	void * (*_wifi_zalloc)(ulong size);                                      /*  93 */
	void * (*_wifi_create_queue)(int queue_len, int item_size);              /*  94 */
	void (*_wifi_delete_queue)(void * queue);                                /*  95 */
	int (*_coex_init)(void);                                                 /*  96 */
	void (*_coex_deinit)(void);                                              /*  97 */
	int (*_coex_enable)(void);                                               /*  98 */
	void (*_coex_disable)(void);                                             /*  99 */
	uint (*_coex_status_get)(void);                                          /* 100 */
	void (*_coex_condition_set)(uint type, int dissatisfy);                  /* 101 */
	int (*_coex_wifi_request)(uint event, uint latency, uint duration);      /* 102 */
	int (*_coex_wifi_release)(uint event);                                   /* 103 */
	int (*_coex_wifi_channel_set)(uchar primary, uchar secondary);           /* 104 */
	int (*_coex_event_duration_get)(uint event, uint *duration);             /* 105 */
	int (*_coex_pti_get)(uint event, uchar *pti);                            /* 106 */
	void (*_coex_schm_status_bit_clear)(uint type, uint status);             /* 107 */
	void (*_coex_schm_status_bit_set)(uint type, uint status);               /* 108 */
	int (*_coex_schm_interval_set)(uint interval);                           /* 109 */
	uint (*_coex_schm_interval_get)(void);                                   /* 110 */
	uchar (*_coex_schm_curr_period_get)(void);                               /* 111 */
	void * (*_coex_schm_curr_phase_get)(void);                               /* 112 */
	int (*_coex_schm_process_restart)(void);                                 /* 113 */
	int (* _coex_schm_register_cb)(int, int (*cb)(int));                     /* 114 */
	int (* _coex_register_start_cb)(int (*cb)(void));                        /* 115 */
	int (*_coex_schm_flexible_period_set)(uchar);                            /* 116 */
	uchar (*_coex_schm_flexible_period_get)(void);                           /* 117 */
	void * (*_coex_schm_get_phase_by_idx)(int);                              /* 118 */
	int              _magic;                            /* 119 */
} wifi_osi_funcs_t;

extern wifi_osi_funcs_t g_wifi_osi_funcs;
extern char *wifi_osi_name[WIFI_OSI_NSLOTS];
extern char *wifi_osi_implname[WIFI_OSI_NSLOTS];
extern int wifi_osi_lastslot;
extern uint wifi_osi_calls[WIFI_OSI_NSLOTS];

/* O layout e contrato: o blob le a versao em +0 e o magic em
 * +0x1dc (wifi_osi_funcs_register, ieee80211_api.o).  Estes
 * typedefs quebram o build se o cabecalho do IDF mudar. */
#define WIFI_OFS(T, m) ((int)((char*)&(((T*)0)->m) - (char*)0))
typedef char wifi_osi_check_size[sizeof(wifi_osi_funcs_t) == 480 ? 1 : -1];
typedef char wifi_osi_check_magic[WIFI_OFS(wifi_osi_funcs_t, _magic) == 0x1dc ? 1 : -1];
typedef char wifi_osi_check_zalloc[WIFI_OFS(wifi_osi_funcs_t, _wifi_zalloc) == 0x174 ? 1 : -1];

#endif
