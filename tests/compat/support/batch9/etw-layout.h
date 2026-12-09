/* Windows public ETW ABI layouts, explicit 8-byte time alignment for x86. */
typedef struct WNODE_HEADER_ {
    ULONG BufferSize;
    ULONG ProviderId;
    ULONGLONG HistoricalContext __attribute__((aligned(8)));
    LONGLONG TimeStamp __attribute__((aligned(8)));
    GUID Guid;
    ULONG ClientContext;
    ULONG Flags;
} WNODE_HEADER_;

typedef struct EVENT_TRACE_PROPERTIES_ {
    WNODE_HEADER_ Wnode;
    ULONG BufferSize;
    ULONG MinimumBuffers;
    ULONG MaximumBuffers;
    ULONG MaximumFileSize;
    ULONG LogFileMode;
    ULONG FlushTimer;
    ULONG EnableFlags;
    LONG AgeLimit;
    ULONG NumberOfBuffers;
    ULONG FreeBuffers;
    ULONG EventsLost;
    ULONG BuffersWritten;
    ULONG LogBuffersLost;
    ULONG RealTimeBuffersLost;
    HANDLE LoggerThreadId;
    ULONG LogFileNameOffset;
    ULONG LoggerNameOffset;
} EVENT_TRACE_PROPERTIES_;


typedef LONGLONG ALIGNED_LONGLONG __attribute__((aligned(8)));

typedef struct TIME_ZONE_INFORMATION_ {
    LONG Bias;
    WCHAR StandardName[32];
    USHORT StandardDate[8];
    LONG StandardBias;
    WCHAR DaylightName[32];
    USHORT DaylightDate[8];
    LONG DaylightBias;
} TIME_ZONE_INFORMATION_;

typedef struct EVENT_TRACE_HEADER_ {
    USHORT Size;
    USHORT FieldTypeFlags;
    UCHAR Type;
    UCHAR Level;
    USHORT Version;
    ULONG ThreadId;
    ULONG ProcessId;
    ALIGNED_LONGLONG TimeStamp;
    GUID Guid;
    ULONG ClientContext;
    ULONG Flags;
} EVENT_TRACE_HEADER_;

typedef struct EVENT_TRACE_ {
    EVENT_TRACE_HEADER_ Header;
    ULONG InstanceId;
    ULONG ParentInstanceId;
    GUID ParentGuid;
    PVOID MofData;
    ULONG MofLength;
    ULONG ClientContext;
} EVENT_TRACE_;

typedef struct TRACE_LOGFILE_HEADER_ {
    ULONG BufferSize;
    ULONG Version;
    ULONG ProviderVersion;
    ULONG NumberOfProcessors;
    ALIGNED_LONGLONG EndTime;
    ULONG TimerResolution;
    ULONG MaximumFileSize;
    ULONG LogFileMode;
    ULONG BuffersWritten;
    GUID LogInstanceGuid;
    PWSTR LoggerName;
    PWSTR LogFileName;
    TIME_ZONE_INFORMATION_ TimeZone;
    ALIGNED_LONGLONG BootTime;
    ALIGNED_LONGLONG PerfFreq;
    ALIGNED_LONGLONG StartTime;
    ULONG ReservedFlags;
    ULONG BuffersLost;
} TRACE_LOGFILE_HEADER_;

typedef struct EVENT_TRACE_LOGFILEW_ {
    PWSTR LogFileName;
    PWSTR LoggerName;
    ALIGNED_LONGLONG CurrentTime;
    ULONG BuffersRead;
    ULONG ProcessTraceMode;
    EVENT_TRACE_ CurrentEvent;
    TRACE_LOGFILE_HEADER_ LogfileHeader;
    PVOID BufferCallback;
    ULONG BufferSize;
    ULONG Filled;
    ULONG EventsLost;
    PVOID EventCallback;
    ULONG IsKernelTrace;
    PVOID Context;
} EVENT_TRACE_LOGFILEW_;

typedef struct EVENT_RECORD_ {
    USHORT Size;
    USHORT HeaderType;
    USHORT Flags;
    USHORT EventProperty;
    ULONG ThreadId;
    ULONG ProcessId;
    ALIGNED_LONGLONG TimeStamp;
    GUID ProviderId;
    USHORT Id;
    UCHAR Version;
    UCHAR Channel;
    UCHAR Level;
    UCHAR Opcode;
    USHORT Task;
    ULONGLONG Keyword __attribute__((aligned(8)));
    ULONGLONG ProcessorTime __attribute__((aligned(8)));
    GUID ActivityId;
    UCHAR ProcessorNumber;
    UCHAR Alignment;
    USHORT LoggerId;
    USHORT ExtendedDataCount;
    USHORT UserDataLength;
    PVOID ExtendedData;
    PVOID UserData;
    PVOID UserContext;
} EVENT_RECORD_;

