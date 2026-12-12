// Идентификаторы ресурсов.
#pragma once

#define IDI_APP                 1

// ---- Полосы значков --------------------------------------------------------
#define IDR_TB20                40
#define IDR_TB40                41
#define IDR_TREE16              42
#define IDR_TREE32              43

// Порядок значков в полосе панели инструментов (tools/make_icons.py).
#define TBI_NEW      0
#define TBI_OPEN     1
#define TBI_SAVE     2
#define TBI_PLAY     3
#define TBI_STOP     4
#define TBI_PLAYALL  5
#define TBI_STOPALL  6
#define TBI_LINK     7
#define TBI_DEVICE   8
#define TBI_POLL     9
#define TBI_WRITE   10
#define TBI_BLOCK   11
#define TBI_SEND    12
#define TBI_PROPS   13
#define TBI_DELETE  14
#define TBI_BROOM   15
#define TBI_HELP    16
#define TBI_SIM     17

// Порядок значков в полосе дерева проекта.
#define TVI_ROOT_    0
#define TVI_LINK     1
#define TVI_DEVICE   2
#define TVI_BIT      3
#define TVI_REG      4
#define TVI_POLL     5
#define TVI_WRITE    6
#define TVI_TABLE    7
#define IDR_MAINMENU            2
#define IDR_ACCEL               3
#define IDR_TREEMENU            4
#define IDR_GRIDMENU            5

// ---- Команды меню ----------------------------------------------------------
#define IDM_FILE_NEW            1001
#define IDM_FILE_OPEN           1002
#define IDM_FILE_SAVE           1003
#define IDM_FILE_SAVEAS         1004
#define IDM_FILE_IMPORT_MB      1005
#define IDM_FILE_EXPORT_CSV     1006
#define IDM_FILE_IMPORT_CSV     1007
#define IDM_FILE_EXPORT_TRAFFIC 1008
#define IDM_FILE_EXIT           1009

#define IDM_EDIT_ADDLINK        1101
#define IDM_EDIT_ADDDEVICE      1102
#define IDM_EDIT_ADDPOLL        1103
#define IDM_EDIT_ADDBLOCK       1104
#define IDM_EDIT_PROPERTIES     1105
#define IDM_EDIT_DELETE         1106
#define IDM_EDIT_SIM            1107
#define IDM_EDIT_FAULT          1108
#define IDM_EDIT_IECPOINTS      1130
#define IDM_EDIT_WRITE          1109
#define IDM_EDIT_FILL           1110
#define IDM_EDIT_CLEARDATA      1111
#define IDM_EDIT_ADDWRITE       1112
#define IDM_EDIT_SENDWRITE      1113
#define IDM_EDIT_VALUE          1114

#define IDM_RUN_START           1201
#define IDM_RUN_STOP            1202
#define IDM_RUN_STARTALL        1203
#define IDM_RUN_STOPALL         1204
#define IDM_RUN_RESETCOUNTERS   1205
#define IDM_RUN_INTERROGATE     1213
#define IDM_RUN_SIMULATION      1206

#define IDM_VIEW_TREE           1301
#define IDM_VIEW_GRID           1302
#define IDM_VIEW_MONITOR        1303
#define IDM_VIEW_LOG            1304
#define IDM_VIEW_PROPS          1305
#define IDM_VIEW_RESETLAYOUT    1306
#define IDM_VIEW_DECODE         1307
#define IDM_VIEW_AUTOSCROLL     1308
#define IDM_VIEW_PLCADDR        1309
#define IDM_VIEW_CLEARMON       1310
#define IDM_VIEW_QUALITY        1311
#define IDM_VIEW_TIME           1312
#define IDM_VIEW_EVENTS         1313
#define IDM_VIEW_THEME_SYSTEM   1314   // тема: как в системе
#define IDM_VIEW_THEME_LIGHT    1315
#define IDM_VIEW_THEME_DARK     1316

#define IDM_FMT_FIRST           1400
#define IDM_FMT_LAST            1419
#define IDM_ORD_FIRST           1420
#define IDM_ORD_LAST            1429

#define IDM_HELP_ABOUT          1501
#define IDM_HELP_MANUAL         1502
#define IDM_HELP_QUICKSTART     1503

// ---- Диалоги ---------------------------------------------------------------
#define IDD_LINK                200
#define IDD_DEVICE              201
#define IDD_BLOCK               202
#define IDD_POLL                203
#define IDD_WRITE               204
#define IDD_SIM                 205
#define IDD_FAULT               206
#define IDD_VALUE               207
#define IDD_ABOUT               208
#define IDD_WRITEDEF            209
#define IDD_PROJECT             210

// ---- Общие -----------------------------------------------------------------
#define IDC_STATIC              -1

// IDD_LINK
#define IDC_LINK_NAME           2001
#define IDC_LINK_KIND           2002
#define IDC_LINK_ROLE           2003
#define IDC_LINK_MODE           2004
#define IDC_LINK_PORT           2005
#define IDC_LINK_BAUD           2006
#define IDC_LINK_DATABITS       2007
#define IDC_LINK_PARITY         2008
#define IDC_LINK_STOP           2009
#define IDC_LINK_FLOW           2010
#define IDC_LINK_RTSTOGGLE      2011
#define IDC_LINK_T35            2012
#define IDC_LINK_HOST           2013
#define IDC_LINK_PORTNUM        2014
#define IDC_LINK_MAXCLI         2015
#define IDC_LINK_NODELAY        2016
#define IDC_LINK_TIMEOUT        2017
#define IDC_LINK_DELAY          2018
#define IDC_LINK_RETRIES        2019
#define IDC_LINK_RECONNECT      2020
#define IDC_LINK_AUTOSTART      2021
#define IDC_LINK_GRP_SERIAL     2022
#define IDC_LINK_GRP_NET        2023
#define IDC_LINK_REFRESH        2024
#define IDC_LINK_HOSTLBL        2025
#define IDC_LINK_GRP_MBP        2026
#define IDC_LINK_MBP_ADAPTER    2027
#define IDC_LINK_MBP_ROUTE      2028
#define IDC_LINK_MBP_PATH       2029
#define IDC_LINK_MBP_UNIT       2030
#define IDC_LINK_MBP_NOTE       2031
#define IDC_LINK_MBP_ROUTELBL   2032
#define IDC_LINK_MBP_NODE       2033
#define IDC_LINK_MBP_NODELBL    2034
#define IDC_LINK_MBP_NET        2035
#define IDC_LINK_MBP_NETLBL     2036
#define IDC_LINK_PROTO          2037
#define IDC_LINK_IECBTN         2038
#define IDC_LINK_MODELBL        2039
#define IDC_LINK_MAXREGS        2040
#define IDC_LINK_MAXREGSLBL     2041

// --- диалог параметров МЭК 60870-5-104
#define IDD_IEC104              212
#define IDC_I104_CA            2601
#define IDC_I104_ORIG          2602
#define IDC_I104_K             2603
#define IDC_I104_W             2604
#define IDC_I104_T0            2605
#define IDC_I104_T1            2606
#define IDC_I104_T2            2607
#define IDC_I104_T3            2608
#define IDC_I104_GI            2609
#define IDC_I104_TIMESYNC      2610
#define IDC_I104_TIMESYNCMS    2611
#define IDC_I104_NOTE          2612
#define IDC_I104_CALBL         2613
#define IDC_I104_GRP104        2614
#define IDC_I104_GRP101        2615
#define IDC_I104_LINKADDR      2616
#define IDC_I104_LINKSIZE      2617
#define IDC_I104_COTSIZE       2618
#define IDC_I104_CASIZE        2619
#define IDC_I104_IOASIZE       2620
#define IDC_I104_CLASS2        2621
#define IDC_I104_GRPMASTER     2622

// --- список точек МЭК и правка одной точки
#define IDD_IECPOINTS           213
#define IDC_IPTS_LIST          2701
#define IDC_IPTS_ADD           2702
#define IDC_IPTS_EDIT          2703
#define IDC_IPTS_DEL           2704
#define IDC_IPTS_CA            2705
#define IDC_IPTS_FROMBLOCK     2706
#define IDC_IPTS_NOTE          2707

#define IDD_IECPOINT            214
#define IDC_IPT_IOA            2801
#define IDC_IPT_TYPE           2802
#define IDC_IPT_NAME           2803
#define IDC_IPT_GROUP          2804
#define IDC_IPT_SPONT          2805
#define IDC_IPT_CMD            2806
#define IDC_IPT_BIND           2807
#define IDC_IPT_TABLE          2808
#define IDC_IPT_ADDR           2809
#define IDC_IPT_FORMAT         2810
#define IDC_IPT_ORDER          2811
#define IDC_IPT_SCALE          2812
#define IDC_IPT_OFFSET         2813
#define IDC_IPT_NOTE           2814

// IDD_DEVICE
#define IDC_DEV_NAME            2101
#define IDC_DEV_UNIT            2102
#define IDC_DEV_LINK            2103
#define IDC_DEV_ENABLED         2104
#define IDC_DEV_STRICT          2105
#define IDC_DEV_BROADCAST       2106
#define IDC_DEV_EXCSTATUS       2107
#define IDC_DEV_SERVERID        2108
#define IDC_DEV_RUNIND          2109
#define IDC_DEV_VENDOR          2110
#define IDC_DEV_PRODUCT         2111
#define IDC_DEV_REV             2112

// IDD_BLOCK
#define IDC_BLK_TABLE           2201
#define IDC_BLK_START           2202
#define IDC_BLK_COUNT           2203
#define IDC_BLK_FILL            2204
#define IDC_BLK_VALUE           2205
#define IDC_BLK_FORMAT          2206
#define IDC_BLK_ORDER           2207
#define IDC_BLK_COMMENT         2208
#define IDC_BLK_NOTE            2209

// IDD_POLL
#define IDC_POLL_NAME           2301
#define IDC_POLL_LINK           2302
#define IDC_POLL_UNIT           2303
#define IDC_POLL_FC             2304
#define IDC_POLL_ADDR           2305
#define IDC_POLL_QTY            2306
#define IDC_POLL_PERIOD         2307
#define IDC_POLL_FORMAT         2308
#define IDC_POLL_ORDER          2309
#define IDC_POLL_SUB1           2310
#define IDC_POLL_SUB2           2311
#define IDC_POLL_ENABLED        2312
#define IDC_POLL_SUB1LBL        2313
#define IDC_POLL_SUB2LBL        2314
#define IDC_POLL_MODE           2315
#define IDC_POLL_MODELBL        2316
#define IDC_POLL_TRACE          2317

// IDD_WRITEDEF
#define IDC_WD_NAME             2331
#define IDC_WD_LINK             2332
#define IDC_WD_UNIT             2333
#define IDC_WD_FC               2334
#define IDC_WD_ADDR             2335
#define IDC_WD_QTY              2336
#define IDC_WD_FORMAT           2337
#define IDC_WD_ORDER            2338
#define IDC_WD_PERIODIC         2339
#define IDC_WD_PERIOD           2340
#define IDC_WD_AND              2341
#define IDC_WD_OR               2342
#define IDC_WD_RADDR            2343
#define IDC_WD_RQTY             2344
#define IDC_WD_ENABLED          2345
#define IDC_WD_HINT             2346
#define IDC_WD_QTYLBL           2347
#define IDC_WD_MASKLBL          2348
#define IDC_WD_READLBL          2349

// IDD_WRITE
#define IDC_WR_UNIT             2401
#define IDC_WR_FC               2402
#define IDC_WR_ADDR             2403
#define IDC_WR_QTY              2404
#define IDC_WR_VALUES           2405
#define IDC_WR_FORMAT           2406
#define IDC_WR_ORDER            2407
#define IDC_WR_AND              2408
#define IDC_WR_OR               2409
#define IDC_WR_HINT             2410

// IDD_SIM
#define IDC_SIM_TABLE           2501
#define IDC_SIM_ADDR            2502
#define IDC_SIM_COUNT           2503
#define IDC_SIM_KIND            2504
#define IDC_SIM_FORMAT          2505
#define IDC_SIM_ORDER           2506
#define IDC_SIM_MIN             2507
#define IDC_SIM_MAX             2508
#define IDC_SIM_STEP            2509
#define IDC_SIM_PERIOD          2510
#define IDC_SIM_ENABLED         2511
#define IDC_SIM_DELETE          2512
#define IDC_SIM_CYCLE           2513
#define IDC_SIM_CYCLELBL        2514
#define IDC_SIM_SRCTABLE        2515
#define IDC_SIM_SRCADDR         2516
#define IDC_SIM_SRCLBL          2517
#define IDC_SIM_SRCADDRLBL      2518
#define IDC_SIM_STEPLBL         2519
#define IDC_SIM_MINLBL          2520
#define IDC_SIM_MAXLBL          2521
#define IDC_SIM_NOTE            2522

// IDD_PROJECT
#define IDC_PRJ_TITLE           2701
#define IDC_PRJ_FILE            2702
#define IDC_PRJ_STATS           2703

// IDD_FAULT
#define IDC_FLT_ENABLED         2601
#define IDC_FLT_DELAY           2602
#define IDC_FLT_JITTER          2603
#define IDC_FLT_DROP            2604
#define IDC_FLT_CORRUPT         2605
#define IDC_FLT_EXC             2606
#define IDC_FLT_LISTEN          2607
#define IDC_FLT_FCLIST          2608
#define IDC_FLT_ALLFC           2609

// IDD_VALUE
#define IDC_VAL_TEXT            2701
#define IDC_VAL_HINT            2702

// --- M-Bus: записи прибора, одна запись, параметры канала, поиск приборов
#define IDM_EDIT_MBUSRECS       1131
#define IDM_EDIT_SHEETS         1132   // листы устройства: какие таблицы есть
#define IDM_EDIT_REGPROPS       1133   // свойства регистра
#define IDM_EDIT_DELREGS        1134   // удалить выбранные регистры
#define IDM_EDIT_ADDRESS        1135   // изменить адрес регистра в ячейке
#define IDM_EDIT_COMMENT        1136   // изменить комментарий в ячейке
#define IDM_EDIT_BITS           1137   // окно «Биты слова»: правка признаков сразу
#define IDM_EDIT_BITROWS        1138   // разложить слово на биты прямо в таблице
#define IDM_EDIT_BACOBJECTS     1139   // объекты BACnet этого устройства
#define IDM_RUN_BACSCAN         1215   // поиск приборов BACnet (Who-Is)
#define IDM_EDIT_EIPPOINTS      1140   // точки EtherNet/IP этого устройства
#define IDM_RUN_EIPSCAN         1216   // поиск приборов EtherNet/IP (ListIdentity)
#define IDM_RUN_MBPSCAN         1217   // поиск узлов Modbus Plus (перебор адресов)
#define IDM_RUN_MBUSSCAN        1214

#define IDD_MBUSRECS            215
#define IDC_MBR_ID             2901
#define IDC_MBR_MAN            2902
#define IDC_MBR_VER            2903
#define IDC_MBR_STATUS         2904
#define IDC_MBR_MEDIUM         2905
#define IDC_MBR_SECONDARY      2906
#define IDC_MBR_LIST           2907
#define IDC_MBR_NOTE           2908
#define IDC_MBR_ADD            2909
#define IDC_MBR_EDIT           2910
#define IDC_MBR_DEL            2911
#define IDC_MBR_TEMPLATE       2912
#define IDC_MBR_UP             2913
#define IDC_MBR_DOWN           2914
#define IDC_MBR_TPL_FIRST      2950

#define IDD_MBUSREC             216
#define IDC_MBRC_NAME          3001
#define IDC_MBRC_VIF           3002
#define IDC_MBRC_DC            3003
#define IDC_MBRC_FN            3004
#define IDC_MBRC_STORAGE       3005
#define IDC_MBRC_TARIFF        3006
#define IDC_MBRC_SUBUNIT       3007
#define IDC_MBRC_VALUE         3008
#define IDC_MBRC_UNIT          3009
#define IDC_MBRC_WRITE         3010
#define IDC_MBRC_BIND          3011
#define IDC_MBRC_TABLE         3012
#define IDC_MBRC_ADDR          3013
#define IDC_MBRC_FORMAT        3014
#define IDC_MBRC_ORDER         3015
#define IDC_MBRC_SCALE         3016
#define IDC_MBRC_OFFSET        3017
#define IDC_MBRC_NOTE          3018

#define IDD_MBUSPARAM           217
#define IDC_MBP_POLL           3101
#define IDC_MBP_INIT           3102
#define IDC_MBP_NOTE           3103

#define IDD_MBUSSCAN            218
#define IDC_MBS_SEC            3201
#define IDC_MBS_PRI            3202
#define IDC_MBS_START          3203
#define IDC_MBS_STOP           3204
#define IDC_MBS_PROGRESS       3205
#define IDC_MBS_LIST           3206
#define IDC_MBS_NOTE           3207
#define IDC_MBS_ADD            3208

// --- свойства регистра (адрес, тип, порядок байт, комментарий)
#define IDD_REG                 220
#define IDC_REG_TABLE          3401
#define IDC_REG_ADDR           3402
#define IDC_REG_FORMAT         3403
#define IDC_REG_ORDER          3404
#define IDC_REG_COMMENT        3405
#define IDC_REG_SPAN           3406

// --- листы устройства
#define IDD_SHEETS              221
#define IDC_SH_COIL            3501
#define IDC_SH_DISCRETE        3502
#define IDC_SH_INPUT           3503
#define IDC_SH_HOLDING         3504
#define IDC_SH_NOTE            3505

// --- биты слова: разложение регистра на шестнадцать признаков
#define IDD_WORDBITS            222

// --- BACnet: параметры канала
#define IDD_BACPARAM            223
#define IDC_BACP_BCAST         3601
#define IDC_BACP_BPORT         3602
#define IDC_BACP_POLL          3603
#define IDC_BACP_COV           3604
#define IDC_BACP_LIFE          3605
#define IDC_BACP_PROCESS       3606
#define IDC_BACP_NOTE          3607

// --- BACnet: список объектов устройства
#define IDD_BACOBJS             224
#define IDC_BAO_LIST           3611
#define IDC_BAO_ADD            3612
#define IDC_BAO_EDIT           3613
#define IDC_BAO_DEL            3614
#define IDC_BAO_UP             3615
#define IDC_BAO_DOWN           3616
#define IDC_BAO_DEVICE         3617
#define IDC_BAO_TPL            3618
#define IDC_BAO_NOTE           3619

// --- BACnet: один объект
#define IDD_BACOBJ              225
#define IDC_BAJ_TYPE           3631
#define IDC_BAJ_INST           3632
#define IDC_BAJ_NAME           3633
#define IDC_BAJ_DESCR          3634
#define IDC_BAJ_UNITS          3635
#define IDC_BAJ_COV            3636
#define IDC_BAJ_CMD            3637
#define IDC_BAJ_WRITE          3638
#define IDC_BAJ_OOS            3639
#define IDC_BAJ_ACTIVE         3640
#define IDC_BAJ_INACTIVE       3641
#define IDC_BAJ_STATES         3642
#define IDC_BAJ_STATETEXT      3643
#define IDC_BAJ_DEFAULT        3644
#define IDC_BAJ_VALUE          3645
#define IDC_BAJ_BIND           3646
#define IDC_BAJ_TABLE          3647
#define IDC_BAJ_ADDR           3648
#define IDC_BAJ_FORMAT         3649
#define IDC_BAJ_ORDER          3650
#define IDC_BAJ_SCALE          3651
#define IDC_BAJ_OFFSET         3652
#define IDC_BAJ_HINT           3653

// --- BACnet: объект Device (прибор)
#define IDD_BACDEV              226
#define IDC_BAD_INST           3661
#define IDC_BAD_VENDOR         3662
#define IDC_BAD_VENDORID       3663
#define IDC_BAD_MODEL          3664
#define IDC_BAD_DESCR          3665
#define IDC_BAD_IP             3666
#define IDC_BAD_PORT           3667
#define IDC_BAD_NET            3668
#define IDC_BAD_MAC            3669
#define IDC_BAD_READOBJS       3670
#define IDC_BAD_NOTE           3671

// --- BACnet: поиск приборов (Who-Is)
#define IDD_BACSCAN             227
#define IDC_BAS_LOW            3681
#define IDC_BAS_HIGH           3682
#define IDC_BAS_START          3683
#define IDC_BAS_STOP           3684
#define IDC_BAS_PROGRESS       3685
#define IDC_BAS_LIST           3686
#define IDC_BAS_ADD            3687
#define IDC_BAS_NOTE           3688
// --- EtherNet/IP: параметры канала
#define IDD_EIPPARAM            228
#define IDC_EIP_POLL           3701
#define IDC_EIP_PACK           3702
#define IDC_EIP_MAXPACK        3703
#define IDC_EIP_ROUTE          3704
#define IDC_EIP_UDPID          3705
#define IDC_EIP_INACT          3706
#define IDC_EIP_BCAST          3707
#define IDC_EIP_NOTE           3708

// --- EtherNet/IP: список точек устройства
#define IDD_EIPPTS              229
#define IDC_EPL_LIST           3711
#define IDC_EPL_ADD            3712
#define IDC_EPL_EDIT           3713
#define IDC_EPL_DEL            3714
#define IDC_EPL_UP             3715
#define IDC_EPL_DOWN           3716
#define IDC_EPL_DEVICE         3717
#define IDC_EPL_TPL            3718
#define IDC_EPL_ASM            3719
#define IDC_EPL_NOTE           3720

// --- EtherNet/IP: одна точка
#define IDD_EIPPT               230
#define IDC_EPT_KIND           3731
#define IDC_EPT_NAME           3732
#define IDC_EPT_CLASS          3733
#define IDC_EPT_INST           3734
#define IDC_EPT_ATTR           3735
#define IDC_EPT_ASMI           3736
#define IDC_EPT_OFF            3737
#define IDC_EPT_TYPE           3738
#define IDC_EPT_BIT            3739
#define IDC_EPT_WRITE          3740
#define IDC_EPT_VALUE          3741
#define IDC_EPT_BIND           3742
#define IDC_EPT_TABLE          3743
#define IDC_EPT_ADDR           3744
#define IDC_EPT_FORMAT         3745
#define IDC_EPT_ORDER          3746
#define IDC_EPT_SCALE          3747
#define IDC_EPT_OFFSET         3748
#define IDC_EPT_HINT           3749
#define IDC_EPT_CLASSLBL       3751
#define IDC_EPT_INSTLBL        3752
#define IDC_EPT_ATTRLBL        3753
#define IDC_EPT_ASMILBL        3754
#define IDC_EPT_OFFLBL         3755

// --- EtherNet/IP: прибор (объект Identity и адрес)
#define IDD_EIPDEV              231
#define IDC_EPD_PRODUCT        3761
#define IDC_EPD_VENDOR         3762
#define IDC_EPD_DEVTYPE        3763
#define IDC_EPD_CODE           3764
#define IDC_EPD_MAJOR          3765
#define IDC_EPD_MINOR          3766
#define IDC_EPD_SERIAL         3767
#define IDC_EPD_HOST           3768
#define IDC_EPD_PORT           3769
#define IDC_EPD_ROUTE          3770
#define IDC_EPD_SLOT           3771
#define IDC_EPD_READTAGS       3772
#define IDC_EPD_NOTE           3773
#define IDC_EPD_STATUS         3774

// --- EtherNet/IP: поиск приборов (ListIdentity)
#define IDD_EIPSCAN             232
#define IDC_EPS_TARGET         3781
#define IDC_EPS_START          3782
#define IDC_EPS_STOP           3783
#define IDC_EPS_PROGRESS       3784
#define IDC_EPS_LIST           3785
#define IDC_EPS_ADD            3786
#define IDC_EPS_NOTE           3787

// --- EtherNet/IP: одна сборка
#define IDD_EIPASM              233
#define IDC_EPA_INST           3791
#define IDC_EPA_SIZE           3792
#define IDC_EPA_WRITE          3793
#define IDC_EPA_NAME           3794
#define IDC_EPA_NOTE           3795

// --- EtherNet/IP: список сборок
#define IDD_EIPASMS             234
#define IDC_EAS_LIST           3801
#define IDC_EAS_ADD            3802
#define IDC_EAS_EDIT           3803
#define IDC_EAS_DEL            3804
#define IDC_EAS_NOTE           3805

#define IDC_WB_FIRST           3600   // 3600…3615 — флажки битов 0…15
#define IDC_WB_LAST            3615
#define IDC_WB_WORD            3620
#define IDC_WB_DEC             3621
#define IDC_WB_HEX             3622
#define IDC_WB_BIN             3623
#define IDC_WB_INFO            3624
#define IDC_WB_ZERO            3625
#define IDC_WB_ONES            3626
#define IDC_WB_INVERT          3627
#define IDC_WB_APPLY           3628

// --- команда из окна мастера (МЭК, M-Bus)
#define IDD_CMD                 219
#define IDC_CMD_TARGET         3301
#define IDC_CMD_KIND           3302
#define IDC_CMD_VALUE          3303
#define IDC_CMD_HINT           3304
#define IDC_CMD_SBO            3305
#define IDC_CMD_STATUS         3306
#define IDC_CMD_SEND           3307
#define IDC_CMD_PRIORITY       3308   // BACnet: приоритет записи 1…16
#define IDC_CMD_PRIORITYLBL    3309

// --- поиск узлов Modbus Plus
#define IDD_MBPSCAN             235
#define IDC_MPS_ADAPTER        3811   // номер устройства MBX или «виртуальная сеть»
#define IDC_MPS_VIA            3812   // маршрут до моста, за которым искать
#define IDC_MPS_FROM           3813
#define IDC_MPS_TO             3814
#define IDC_MPS_FC             3815
#define IDC_MPS_ADDR           3816
#define IDC_MPS_TIMEOUT        3817
#define IDC_MPS_DISCOVER       3818   // полный поиск: за каждым найденным узлом
#define IDC_MPS_START          3819
#define IDC_MPS_STOP           3820
#define IDC_MPS_PROGRESS       3821
#define IDC_MPS_LIST           3822
#define IDC_MPS_LOG            3823
#define IDC_MPS_NOTE           3824
