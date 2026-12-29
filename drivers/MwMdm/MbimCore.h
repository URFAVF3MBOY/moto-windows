/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Changed for the MT6855 modem by the moto-windows project. */
/*
 * MBIM 1.0 function emulation over the modem's AT port.
 *
 * The MBBCx client hands host fragments to MbimCoreSubmitFragment and pulls
 * device fragments with MbimCoreFetchResponse. Requests are answered from
 * cached state or by running AT commands through AtEngine. Bytes from the
 * modem's AT channel go to MbimCoreAtReceive; the boot layer reports the
 * modem state with MbimCoreSetModemState. MbimCoreTick drives every time
 * limit: call it every few milliseconds from MbimModemBooting on.
 *
 * Every entry point must be called under one lock at PASSIVE_LEVEL. Io
 * callbacks run with that lock held and must not call back into the core:
 * record the event and act on it after releasing the lock.
 */
#ifndef MTK_WWAN_MBIM_CORE_H
#define MTK_WWAN_MBIM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "AtEngine.h"

#define MBIM_CORE_MIN_CONTROL_TRANSFER 64U
#define MBIM_CORE_MAX_CONTROL_TRANSFER 4096U
#define MBIM_CORE_REASSEMBLY_BYTES 4096U
#define MBIM_CORE_BUILD_BYTES 16384U
#define MBIM_CORE_OUT_QUEUE_BYTES 32768U
#define MBIM_CORE_INDICATION_HEADROOM 4096U
#define MBIM_CORE_PENDING_COMMANDS 8U
#define MBIM_CORE_MAX_SESSIONS 8U
#define MBIM_CORE_SMS_RECORDS 64U
#define MBIM_CORE_SMS_PDU_BYTES 200U
#define MBIM_CORE_PROVIDERS 16U
#define MBIM_CORE_MAX_DNS 2U
#define MBIM_CORE_AIDS 2U
#define MBIM_CORE_ATTACH_CONTEXTS 3U
#define MBIM_CORE_SERVICES 3U
#define MBIM_CORE_TASKS 32U
#define MBIM_CORE_FRAGMENT_TIMEOUT_MS 1250U

#define MBIM_CORE_MODEM_READY_WAIT_MS 10000U
#define MBIM_CORE_SYNC_ATTEMPTS 2U
#define MBIM_CORE_SIM_BUSY_MS 200U
#define MBIM_CORE_SIM_BUSY_TRIES 30U
#define MBIM_CORE_CAPS_WAIT_MS 8000U
#define MBIM_CORE_INTERFACE_WAIT_MS 10000U

typedef enum {
  MbimModemOff = 0,
  MbimModemBooting,
  MbimModemReady,
  MbimModemFailed
} MBIM_CORE_MODEM_STATE;

typedef enum {
  MbimCoreOk = 0,
  MbimCoreInvalid,
  MbimCoreEmpty,
  MbimCoreBufferTooSmall
} MBIM_CORE_RESULT;

typedef enum {
  MbimAtNone = 0,
  MbimAtSync,
  MbimAtResetProfile,
  MbimAtEchoOff,
  MbimAtErrorNumeric,
  MbimAtImei,
  MbimAtFirmware,
  MbimAtEventIndicators,
  MbimAtSimEvents,
  MbimAtProtocols,
  MbimAtBootMode,
  MbimAtCsReport,
  MbimAtPsReport,
  MbimAtContextEvents,
  MbimAtSignalReport,
  MbimAtDataAllow,
  MbimAtRadioOn,
  MbimAtRadioOff,
  MbimAtRadioQuery,
  MbimAtPinQuery,
  MbimAtPinEnter,
  MbimAtPinUnblock,
  MbimAtPinRetries,
  MbimAtFacilityLock,
  MbimAtFacilityQuery,
  MbimAtPinChange,
  MbimAtImsi,
  MbimAtIccid,
  MbimAtOwnNumbers,
  MbimAtSimAd,
  MbimAtSimSpn,
  MbimAtCsQuery,
  MbimAtPsQuery,
  MbimAtCopsNumeric,
  MbimAtCopsLong,
  MbimAtCopsQuery,
  MbimAtCopsAuto,
  MbimAtCopsManual,
  MbimAtCopsScan,
  MbimAtAttachQuery,
  MbimAtAttachSet,
  MbimAtSignal,
  MbimAtAccessLock,
  MbimAtAccessClear,
  MbimAtAccessName,
  MbimAtAccessParameters,
  MbimAtContextActivate,
  MbimAtContextDeactivate,
  MbimAtContextConfirm,
  MbimAtContextCause,
  MbimAtInterfaceUp,
  MbimAtInterfaceDown,
  MbimAtInterfaceInfo,
  MbimAtContextRead,
  MbimAtSmsPduMode,
  MbimAtSmsIndications,
  MbimAtSmsStorageSelect,
  MbimAtSmsStorage,
  MbimAtSmscQuery,
  MbimAtSmscSet,
  MbimAtSmsList,
  MbimAtSmsReadIndex,
  MbimAtSmsSend,
  MbimAtSmsDeleteIndex,
  MbimAtSmsDeleteFlag,
  MbimAtAttachEvents,
  MbimAtDataSim,
  MbimAtDataSettings,
  MbimAtAttachAccess,
  MbimAtImsSetup,
  MbimAtRat,
  MbimAtLteOnly,
  MbimAtWifiState,
  MbimAtWifiAssociation,
  MbimAtRfIndex,
  MbimAtImsName,
  MbimAtImsParameters,
  MbimAtMobileData,
  MbimAtImsConfirm,
  MbimAtRange,
  MbimAtNetName,
  MbimAtNetParameters,
  MbimAtAppName,
  MbimAtAppParameters,
  MbimAtAdminName,
  MbimAtAdminParameters,
  MbimAtCount
} MBIM_AT_ID;

typedef struct {
  uint32_t MaxControlTransfer;
  uint32_t MaxSessions;
  uint32_t DefaultMtu;
  const char *HardwareInfo;
  bool RadioOff;
} MBIM_CORE_CONFIG;

typedef struct {
  bool Present;
  uint8_t Address[4];
  uint32_t PrefixLength;
  uint32_t DnsCount;
  uint8_t Dns[MBIM_CORE_MAX_DNS][4];
  uint32_t Mtu;
} MBIM_CORE_IPV4;

typedef struct {
  bool Present;
  uint8_t Address[16];
  uint32_t PrefixLength;
  uint32_t DnsCount;
  uint8_t Dns[MBIM_CORE_MAX_DNS][16];
  uint32_t Mtu;
} MBIM_CORE_IPV6;

typedef struct {
  uint32_t SessionId;
  uint32_t Interface;
  uint32_t IpType;
  MBIM_CORE_IPV4 V4;
  MBIM_CORE_IPV6 V6;
} MBIM_CORE_IP_INFO;

typedef struct {
  uint32_t InDiscards;
  uint32_t InErrors;
  uint64_t InOctets;
  uint64_t InPackets;
  uint64_t OutOctets;
  uint64_t OutPackets;
  uint32_t OutErrors;
  uint32_t OutDiscards;
} MBIM_CORE_PACKET_STATS;

typedef struct {
  void *Context;
  bool (*AtWrite)(void *Context, const uint8_t *Data, size_t Length);
  void (*ResponseAvailable)(void *Context);
  void (*DataSessionChanged)(void *Context, uint32_t SessionId, bool Up,
                             const MBIM_CORE_IP_INFO *Info);
  void (*GetPacketStatistics)(void *Context, MBIM_CORE_PACKET_STATS *Stats);
} MBIM_CORE_IO;

typedef struct {
  uint8_t ContextType[16];
  uint32_t IpType;
  uint32_t Auth;
  char Apn[101];
  char User[65];
  char Password[65];
} MBIM_CORE_ACCESS;

typedef struct {
  uint32_t Source;
  MBIM_CORE_ACCESS Access;
} MBIM_CORE_ATTACH;

typedef struct {
  uint32_t TransactionId;
  uint32_t Routine;
  uint32_t SimGeneration;
  uint32_t Service;
  uint32_t Cid;
  uint32_t CommandType;
  uint64_t DueMs;
  union {
    struct {
      uint32_t State;
    } Radio;
    struct {
      uint32_t Type;
      uint32_t Operation;
      char Pin[17];
      char NewPin[17];
    } Pin;
    struct {
      uint32_t Action;
      char ProviderId[8];
    } Register;
    struct {
      uint32_t Action;
    } Packet;
    struct {
      uint32_t SessionId;
      MBIM_CORE_ACCESS Access;
    } Connect;
    struct {
      MBIM_CORE_ATTACH Contexts[MBIM_CORE_ATTACH_CONTEXTS];
    } Attach;
    struct {
      uint32_t Flag;
      uint32_t Index;
    } Sms;
    struct {
      uint32_t TpduLength;
      char Hex[AT_ENGINE_MAX_PAYLOAD];
    } SmsSend;
    struct {
      char Address[24];
      uint32_t Type;
    } Smsc;
  } P;
} MBIM_CORE_COMMAND;

typedef struct {
  uint32_t AtIndex;
  uint32_t Status;
  uint32_t PduLength;
  uint8_t Pdu[MBIM_CORE_SMS_PDU_BYTES];
} MBIM_CORE_SMS_RECORD;

typedef struct {
  char Id[8];
  char Name[41];
  uint32_t Stat;
} MBIM_CORE_PROVIDER;

typedef struct {
  uint32_t Stat;
  uint32_t Act;
  uint32_t RejectCause;
} MBIM_CORE_REGISTRATION;

typedef struct {
  uint32_t State;
  uint32_t NwError;
  MBIM_CORE_ACCESS Access;
  uint32_t AidCount;
  uint32_t Aids[MBIM_CORE_AIDS];
  uint32_t InterfaceId;
  MBIM_CORE_IP_INFO Ip;
} MBIM_CORE_SESSION;

typedef struct {
  uint32_t AtId;
  uint32_t Args[2];
} MBIM_CORE_TASK;

typedef struct {
  uint32_t Routine;
  uint32_t Step;
  uint32_t SimGeneration;
  bool InFlight;
  bool HasCommand;
  MBIM_CORE_COMMAND Command;
  uint32_t AtId;
  uint32_t Tag;
  AT_RESULT Result;
  uint32_t Error;
  bool GotLine;
  uint32_t FinalStatus;
  uint32_t Index;
  uint32_t Aux;
  uint32_t Cause;
  uint64_t WaitUntil;
  uint64_t Deadline;
  bool AccessLocked;
  bool InterfaceUp;
  bool SmsHeaderPending;
  uint32_t SmsHeaderIndex;
  uint32_t SmsHeaderStatus;
  uint32_t SmsReference;
  uint32_t InterfaceId;
  MBIM_CORE_IP_INFO Ip;
} MBIM_CORE_OP;

enum {
  MbimInitReadyUrc = 1U,
  MbimInitDeviceIdRead = 2U,
  MbimInitFirmwareQueryDone = 4U,
  MbimInitFirmwareRead = 8U,
  MbimInitCapsDeadline = 16U,
  MbimInitCompleted = 32U
};

typedef struct {
  uint32_t ModemState;
  uint32_t InitDone;
  uint32_t InitFailures;
  uint32_t ReadyState;
  uint32_t RadioOn;
  uint32_t RegisterState;
  uint32_t PacketState;
  uint32_t SessionsUp;
  uint32_t AtTimeouts;
  uint32_t FailedAtId;
  uint32_t FailedAtResult;
  uint32_t FailedAtError;
  uint32_t ConnectAtId;
  uint32_t ConnectResult;
  uint32_t ConnectError;
  uint32_t ConnectCause;
  uint32_t RadioWanted;
  uint32_t RejectCause;
  uint32_t AttachAccess;
  uint32_t LastInitAtId;
  uint32_t InitFlags;
} MBIM_CORE_SNAPSHOT;

typedef struct {
  MBIM_CORE_CONFIG Config;
  MBIM_CORE_IO Io;
  AT_ENGINE At;
  uint64_t Now;
  uint32_t AtSeq;

  bool Opened;
  uint32_t Mct;
  bool ReasmActive;
  uint32_t ReasmTid;
  uint32_t ReasmTotal;
  uint32_t ReasmNext;
  size_t ReasmLength;
  uint64_t ReasmDeadline;
  uint8_t Reasm[MBIM_CORE_REASSEMBLY_BYTES];
  uint8_t Build[MBIM_CORE_BUILD_BYTES];
  uint8_t Out[MBIM_CORE_OUT_QUEUE_BYTES];
  size_t OutUsed;
  uint32_t OutFragment;
  uint32_t OutChunkBytes;
  bool SubscribeAll;
  bool SubscribeServiceAll[MBIM_CORE_SERVICES];
  uint32_t SubscribeMask[MBIM_CORE_SERVICES];

  MBIM_CORE_COMMAND Pending[MBIM_CORE_PENDING_COMMANDS];
  uint32_t PendingCount;
  MBIM_CORE_OP Op;
  uint32_t Jobs;
  MBIM_CORE_TASK Tasks[MBIM_CORE_TASKS];
  uint32_t TaskCount;
  uint32_t ModemState;
  bool InitPending;
  bool InitDone;
  uint64_t InitAt;
  bool ModemReadyUrc;

  char Imei[24];
  char Firmware[64];
  bool SwRadioOn;
  bool DesiredRadioOn;

  bool SimAbsent;
  uint32_t SimGeneration;
  uint32_t SimBusyTries;
  uint64_t SubscriberAt;
  uint32_t Cpin;
  uint32_t ReadyState;
  uint32_t IndicatedReadyState;
  char Imsi[17];
  char Iccid[24];
  char Numbers[2][24];
  uint32_t NumberCount;
  uint32_t Retries[4];
  bool Pin1Enabled;
  bool Pin1Known;
  uint32_t MncLength;
  char Spn[33];

  MBIM_CORE_REGISTRATION Reg[2];
  uint32_t CopsMode;
  char ProviderId[8];
  char ProviderName[41];
  char ManualProviderId[8];
  uint32_t AttachState;
  uint32_t IndicatedRegisterState;
  uint32_t IndicatedDataClass;
  char IndicatedProviderId[8];
  uint32_t IndicatedPacketState;
  uint32_t IndicatedPacketClass;
  uint32_t Rssi;
  uint32_t ErrorRate;
  uint32_t SignalInterval;
  uint32_t RssiThreshold;
  uint32_t ErrorRateThreshold;
  uint32_t IndicatedRssi;
  uint32_t IndicatedErrorRate;
  uint64_t LastSignalIndication;
  uint64_t SignalAt;
  uint32_t IdleHint;
  MBIM_CORE_PROVIDER Providers[MBIM_CORE_PROVIDERS];
  uint32_t ProviderCount;

  MBIM_CORE_ATTACH Attach[MBIM_CORE_ATTACH_CONTEXTS];
  char AttachImsi[17];
  uint32_t AttachRoaming;
  MBIM_CORE_ACCESS LteAccess;
  bool LteChanged;
  bool IndicatedLte;

  MBIM_CORE_SESSION Sessions[MBIM_CORE_MAX_SESSIONS];

  uint32_t SmsUsed;
  uint32_t SmsTotal;
  bool SmsReady;
  bool SmsStorageKnown;
  uint32_t IndicatedSmsStorage;
  char Smsc[24];
  MBIM_CORE_SMS_RECORD SmsRecords[MBIM_CORE_SMS_RECORDS];
  uint32_t SmsRecordCount;

  struct {
    uint32_t Id;
    bool Told;
    uint64_t Until;
    char Suffix[24];
    char Prefix[24];
  } Range[4];
  MBIM_CORE_SNAPSHOT Stats;
} MBIM_CORE;

void MbimCoreRange(MBIM_CORE *Core, uint32_t Channel, const uint8_t *Prefix,
                   uint64_t NowMs);

void MbimCoreInitialize(MBIM_CORE *Core, const MBIM_CORE_CONFIG *Config,
                        const MBIM_CORE_IO *Io);

MBIM_CORE_RESULT MbimCoreSubmitFragment(MBIM_CORE *Core, const void *Data,
                                        size_t Length, uint64_t NowMs);

MBIM_CORE_RESULT MbimCoreFetchResponse(MBIM_CORE *Core, void *Buffer,
                                       size_t Capacity, size_t *Length,
                                       bool *More);

void MbimCoreAtReceive(MBIM_CORE *Core, const void *Data, size_t Length,
                       uint64_t NowMs);

void MbimCoreSetModemState(MBIM_CORE *Core, MBIM_CORE_MODEM_STATE State,
                           uint64_t NowMs);

void MbimCoreTick(MBIM_CORE *Core, uint64_t NowMs);

uint64_t MbimCoreNextDeadline(const MBIM_CORE *Core);

void MbimCoreGetSnapshot(const MBIM_CORE *Core, MBIM_CORE_SNAPSHOT *Snapshot);

#endif
