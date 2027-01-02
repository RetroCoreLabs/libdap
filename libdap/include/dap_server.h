/*
 * Copyright (c) 2025 Ronny Hansen
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file dap_server.h
 * @brief Server implementation for the DAP library
 */

#ifndef ND100X_DAP_SERVER_H
#define ND100X_DAP_SERVER_H


#define DEBUG_LOG_ENABLED 0

// Debug logging macro
#define DAP_SERVER_DEBUG_LOG(...)                                   \
    do                                                              \
    {                                                               \
        if (DEBUG_LOG_ENABLED) {                                     \
            fprintf(stderr, "[DAP SERVER %s:%d] ", __func__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                               \
            fprintf(stderr, "\n");                                      \
            fflush(stderr);                                             \
        }                                                           \
    } while (0)

    

// Define MAX_BREAKPOINTS if not already defined
#ifndef MAX_BREAKPOINTS
#define MAX_BREAKPOINTS 100 // Maximum number of breakpoints
#endif

#include <dap_protocol.h>
#include <dap_transport.h>
#include <dap_types.h>


// Forward declaration of DAPServer
typedef struct DAPServer DAPServer;

/**
 * @struct DAPClientCapabilities
 * @brief Capabilities reported by the client during initialization
 * @details These properties are sent from the client to the debug adapter in the 'initialize' request
 */
typedef struct DAPClientCapabilities
{
    /**
     * @brief The ID of the client using this adapter
     * @details Optional field, e.g., "vscode"
     */
    char *clientID;

    /**
     * @brief The human-readable name of the client using this adapter
     * @details Optional field, e.g., "Visual Studio Code"
     */
    char *clientName;

    /**
     * @brief The ID of the debug adapter
     * @details Required field, e.g., "ND-100 Assembly"
     */
    char *adapterID;

    /**
     * @brief The ISO-639 locale of the client using this adapter
     * @details E.g., en-US or de-CH
     */
    char *locale;

    /**
     * @brief Whether line numbers are 1-based (true) or 0-based (false)
     * @details Default is true (1-based)
     */
    bool linesStartAt1;

    /**
     * @brief Whether column numbers are 1-based (true) or 0-based (false)
     * @details Default is true (1-based)
     */
    bool columnsStartAt1;

    /**
     * @brief Format in which paths are specified
     * @details Values: 'path' (native format, default), 'uri', etc.
     */
    char *pathFormat;

    /**
     * @brief Whether client supports the 'type' attribute for variables
     */
    bool supportsVariableType;

    /**
     * @brief Whether client supports the paging of variables
     */
    bool supportsVariablePaging;

    /**
     * @brief Whether client supports the runInTerminal request
     */
    bool supportsRunInTerminalRequest;

    /**
     * @brief Whether client supports memory references
     */
    bool supportsMemoryReferences;

    /**
     * @brief Whether client supports progress reporting
     */
    bool supportsProgressReporting;

    /**
     * @brief Whether client supports the invalidated event
     */
    bool supportsInvalidatedEvent;

    /**
     * @brief Whether client supports the memory event
     */
    bool supportsMemoryEvent;

    /**
     * @brief Whether client supports the argsCanBeInterpretedByShell attribute on runInTerminal
     */
    bool supportsArgsCanBeInterpretedByShell;

    /**
     * @brief Whether client supports the startDebugging request
     */
    bool supportsStartDebuggingRequest;

    /**
     * @brief Whether client will interpret ANSI escape sequences in output
     */
    bool supportsANSIStyling;
} DAPClientCapabilities;

/**
 * @struct DAPResponse
 * @brief Response structure for DAP commands
 */
typedef struct
{
    bool success;        /**< Whether the command succeeded */
    char *data;          /**< Response data (JSON string) */
    size_t data_size;    /**< Size of response data */
    char *error_message; /**< Error message if failed, NULL if succeeded */
    int request_seq;     /**< Sequence number of the original request */
    int sequence;        /**< Sequence number of the response */
} DAPResponse;


/**
 * @struct Register
 * @brief Structure representing a CPU register
 */
typedef struct 
{
    const char* name;   /**< Register name */
    uint16_t value;     /**< Register value */
    const char* type;   /**< Register type (integer, bitmask, octal, etc.) */
    bool has_nested;    /**< Whether this register has nested variables (like status flags) */
    int nested_ref;     /**< Reference number for nested variables */
} Register;

/**
 * @struct StatusFlag
 * @brief Structure representing a status flag bit
 */
typedef struct 
{
    const char* name;   /**< Flag name */
    bool value;         /**< Flag value (true/false) */
    const char* type;   /**< Flag type */
} StatusFlag;

/**
 * @struct DAPServerConfig
 * @brief Configuration for the DAP server
 */
typedef struct
{
    const char *program_path;                 /**< Program path */
    DAPTransportConfig transport;             /**< Transport configuration */
} DAPServerConfig;



/**
 * @enum StepGranularity
 * @brief Granularity options for stepping commands (per DAP spec)
 */
typedef enum {
    /// @brief Step by statement (default) - Stop at next source statement (PC at different line or new symbol)
    DAP_STEP_GRANULARITY_STATEMENT,     
    /// @brief Step by a single instruction - Stop after next machine instruction (PC += 1 instruction))
    DAP_STEP_GRANULARITY_INSTRUCTION, 
    /// @brief Step by source line - Stop at next different source line
    DAP_STEP_GRANULARITY_LINE,        
} StepGranularity;

/**
 * @struct DAPCommandHandler
 * @brief Command handler function type
 */
typedef int (*DAPCommandHandler)(DAPServer *server, cJSON *args, DAPResponse *resp);

/**
 * @struct StepCommandContext
 * @brief Context for step commands (stepIn, stepOut, next)
 */
typedef struct {
    int thread_id;               /**< Thread ID to step */
    bool single_thread;          /**< Whether to step only the specified thread */
    StepGranularity granularity; /**< Step granularity (instruction, line, statement) */
    int target_id;               /**< Target ID (used for stepIn) */
} StepCommandContext;

/// @brief ContinueCommandContext
/// @brief Context for continue command
typedef struct {
    int thread_id;               /**< Thread ID to continue */    

    ///## Return results

    /// @brief Indicates if all threads were resumed or just one thread
    bool all_threads_continue;   /**< Whether to continue all threads */
} ContinueCommandContext;

/**
 * @struct BreakpointCommandContext
 * @brief Context for breakpoint commands
 */
typedef struct {
    const char* source_path;           /**< Source file path */
    const char* source_name;           /**< Source file name */
    bool source_modified;              /**< Whether the source file has been modified */
    DAPBreakpoint* breakpoints;        /**< Array of breakpoint objects */
    int breakpoint_count;              /**< Number of breakpoints */
    //int* lines;                        /**< Legacy: Simple line array */
    //bool use_lines_array;              /**< Whether to use simplified lines array */
} BreakpointCommandContext;

/**
 * @struct InstructionBreakpointCommandContext
 * @brief Context for setInstructionBreakpoints command
 */
typedef struct {
    DAPBreakpoint* breakpoints;        /**< Array of breakpoint results */
    int breakpoint_count;              /**< Number of breakpoints */
    uint32_t* addresses;               /**< Array of instruction addresses */
    int* offsets;                      /**< Array of offsets from address */
    char** conditions;                 /**< Array of condition expressions */
    char** hit_conditions;             /**< Array of hit conditions, NULL entries where none */
} InstructionBreakpointCommandContext;

/**
 * @struct DataBreakpointInfoCommandContext
 * @brief Context for dataBreakpointInfo command (DAP spec)
 */
typedef struct {
    int variables_reference;         /**< Optional variablesReference */
    const char* name;                /**< Variable name or memory address expression */
    int frame_id;                    /**< Optional stack frame ID */
    int bytes;                       /**< Optional byte count for memory range */
    bool as_address;                 /**< Interpret name as memory address */
    // Response fields (filled by callback)
    const char* data_id;             /**< Identifier for the data breakpoint (NULL if not supported) */
    const char* description;         /**< Human-readable description */
    bool supports_read;              /**< Access type: read supported */
    bool supports_write;             /**< Access type: write supported */
    bool supports_read_write;        /**< Access type: readWrite supported */
    bool can_persist;                /**< Whether breakpoint can persist across sessions */
} DataBreakpointInfoCommandContext;

/**
 * @struct SetDataBreakpointsCommandContext
 * @brief Context for setDataBreakpoints command (DAP spec)
 */
typedef struct {
    int breakpoint_count;            /**< Number of data breakpoints */
    char** data_ids;                 /**< Array of dataId strings */
    char** access_types;             /**< Array of access type strings (read/write/readWrite) */
    char** conditions;               /**< Array of optional condition expressions */
    char** hit_conditions;           /**< Array of optional hit condition expressions */
    DAPBreakpoint* breakpoints;      /**< Array of breakpoint results (filled by callback) */
} SetDataBreakpointsCommandContext;

/**
 * @struct ExceptionBreakpointCommandContext
 * @brief Context for exception breakpoint commands
 */
typedef struct {
    const char** filters;        /**< Array of exception filter IDs */
    size_t filter_count;         /**< Number of filters */
    const char** conditions;     /**< Array of filter conditions */
    size_t condition_count;      /**< Number of conditions */
} ExceptionBreakpointCommandContext;

/**
 * @struct StackTraceFormat
 * @brief Format options for stack trace requests
 */
typedef struct {
    bool parameters;          /**< Include parameter information */
    bool parameter_types;     /**< Include parameter type information */
    bool parameter_names;     /**< Include parameter name information */
    bool parameter_values;    /**< Include parameter value information */
    bool line;                /**< Include line information */
    bool module;              /**< Include module information */
    bool include_all;         /**< Include all possible information */
} StackTraceFormat;

/**
 * @struct StackTraceCommandContext
 * @brief Context for stack trace command
 */
typedef struct {
    int start_frame;             /**< Starting frame index */
    int levels;                  /**< Number of frames to retrieve */
    StackTraceFormat format;     /**< Format options for the response */
    
    // Results
    DAPStackFrame *frames;       /**< Stack frames array to be filled by callback */
    int frame_count;             /**< Number of frames in the array */
    int total_frames;            /**< Total number of frames available */
} StackTraceCommandContext;

/**
 * @struct DAPStackFrameResponse
 * @brief Response structure for stack frames that callbacks can fill
 */
typedef struct {
    int id;                 /**< Frame ID (typically 0 for the top frame) */
    char* name;             /**< Name of the frame (e.g., function name) */
    int line;               /**< Source line number */
    int column;             /**< Source column number */
    char* source_path;      /**< Path to the source file */
    char* source_name;      /**< Name of the source file */
    bool valid;             /**< Whether this frame is valid/populated */
} DAPStackFrameResponse;

/**
 * @struct LaunchCommandContext
 * @brief Context structure for the DAP 'launch' request command
 * 
 * This structure holds all the parameters and state needed to process a launch request
 * according to the Debug Adapter Protocol specification.
 * 
 * The launch request is used to start debugging a program. The debug adapter first
 * configures everything for debugging the program and then starts it. Some debug
 * adapters support running the program without debugging (if noDebug is true).
 * 
 * Field Descriptions (from DAP Specification):
 * @param program_path Required. Path to the program to debug. This can be an absolute 
 *                    or relative path, and should point to the debuggee executable.
 * 
 * @param source_path Optional. Path to the main source file. Used for source mapping
 *                    and as the initial file shown in the debug UI.
 * 
 * @param map_path Optional. Path to debug symbol/mapping file if separate from executable.
 *                Used for source-level debugging and variable inspection.
 * 
 * @param working_directory Optional. Current working directory for the debuggee.
 *                         If not specified, the debugger's CWD is used.
 * 
 * @param no_debug Optional. If true, the program is launched without debugging.
 *                Allows running program at full speed with no debug features.
 * 
 * @param stop_at_entry Optional. If true, the debugger should stop at the entry point
 *                      of the program. Default is implementation-dependent.
 * 
 * @param args Optional. Command line arguments to pass to the program.
 *             Stored as an array of strings.
 * 
 * @param args_count Number of command line arguments in the args array.
 * 
 * @param launch_args Optional. Additional implementation-specific launch arguments.
 *                    Can be used for language/runtime specific options.
 */
typedef struct {
    char* program_path;       /**< Path to the program to be debugged */
    char* source_path;        /**< Path to the source file */
    char* map_path;           /**< Path to the map file (for debugging symbols) */
    char* working_directory;  /**< Working directory for the debuggee */
    bool no_debug;                  /**< Whether to run without debugging support */
    bool stop_at_entry;             /**< Whether to stop at program entry point */
    char** args;                    /**< Command line arguments array */
    int args_count;                 /**< Number of command line arguments */
    void* launch_args;              /**< Additional language-specific launch args */
    char** source_paths;            /**< Array of directories to search for source files */
    int source_paths_count;         /**< Number of source path entries */
} LaunchCommandContext;

/**
 * @struct RestartCommandContext
 * @brief Context for restart command
 */
typedef struct {
    bool no_debug;                  /**< Whether to restart without debugging support */
    void* restart_args;             /**< Additional language-specific restart args */
} RestartCommandContext;

/**
 * @struct DisconnectCommandContext
 * @brief Context for disconnect command
 */
typedef struct {
    bool terminate_debuggee;        /**< Whether to terminate the debuggee when disconnecting */
    bool suspend_debuggee;          /**< Whether to suspend the debuggee when disconnecting */
    bool restart;                   /**< Whether this disconnect is part of a restart sequence */
} DisconnectCommandContext;


typedef struct {
    char *address;
    char *instruction;
    char *symbol;
    char *source_path;   /**< source file of the instruction (DAP DisassembledInstruction.location), or NULL; owned */
    int   line;          /**< its source line, or 0 when not known */
} DisassembleInstruction;


/**
 * @struct DisassembleCommandContext
 * @brief Context for disassemble command
 */
typedef struct {
    uint32_t memory_reference;      /**< Memory reference to the function to disassemble (required) */
    int offset;                     /**< Offset (in bytes) to add to the memory reference before disassembling (optional) */
    int instruction_offset;         /**< Offset (in instructions) to add to the memory reference before disassembling (optional) */
    int instruction_count;          /**< Number of instructions to disassemble (optional, defaults to 10) */
    bool resolve_symbols;           /**< Whether to return symbols with the disassembled instructions (optional, default: false) */
    DAPDataBreakpointAddressSpace address_space; /**< Parsed from optional prefix on memoryReference (ispace:/dspace:/phys:) */
    int8_t pil;                     /**< Program Interrupt Level (-1=current, 0-15=specific). Parsed from @N suffix. */

    // Return data
    DisassembleInstruction *instructions;
    int actual_instruction_count;
} DisassembleCommandContext;

/**
 * @struct ReadMemoryCommandContext
 * @brief Context for readMemory command
 */
typedef struct {
    uint32_t memory_reference;      /**< Memory reference (required) */
    int offset;                     /**< Offset in bytes to add to the memory reference- Can be positive or negative (optional) */
    int count;                      /**< Number of bytes to read (required) */
    DAPDataBreakpointAddressSpace address_space; /**< Parsed from optional prefix on memoryReference (phys:/ispace:/dspace:) */
    int8_t pil;                     /**< Program Interrupt Level (-1=current, 0-15=specific). Parsed from @N suffix. */

    // Results - populated by the command handler
    char *base64_data;              /**< Base64 encoded data read from memory (optional) */
    size_t unreadable_bytes;        /**< Number of bytes that were not readable (optional) */
} ReadMemoryCommandContext;

/**
 * @struct WriteMemoryCommandContext
 * @brief Context for writeMemory command
 */
typedef struct {
    uint32_t memory_reference;      /**< Memory reference (required) */
    int offset;                    /**< Offset in bytes to add to the memory reference- Can be positive or negative (optional) */
    char* data;                     /**< Data to write in base64 encoding (required) */
    bool allow_partial;             /**< Whether to allow partial writes (optional) */
    DAPDataBreakpointAddressSpace address_space; /**< Parsed from optional prefix on memoryReference (phys:/ispace:/dspace:) */
    int8_t pil;                     /**< Program Interrupt Level (-1=current, 0-15=specific). Parsed from @N suffix. */

    // Results - populated by the command handler
    uint16_t bytes_written;          /**< Number of bytes written (optional) */
} WriteMemoryCommandContext;

/**
 * @struct ScopesCommandContext
 * @brief Context for scopes command
 */
typedef struct {
    int frame_id;                   /**< Stack frame ID for which to retrieve scopes (required) */
    
    // Results - populated by the command handler
    DAPScope* scopes;              /**< Array of scopes filled by callback */
    int scope_count;               /**< Number of scopes in the array */
} ScopesCommandContext;

/**
 * @struct EvaluateCommandContext
 * @brief Context for evaluate command
 */
typedef struct {
    const char* expression;         /**< Expression to evaluate (required) */
    int frame_id;                   /**< Stack frame context for evaluation (optional, -1 if not set) */
    const char* context;            /**< Context in which evaluate is called: "watch", "repl", "hover", "variables" */

    // Results - populated by the command handler
    const char* result;             /**< String representation of the result */
    const char* type;               /**< Type of the result (optional) */
    int variables_reference;        /**< Reference to children if result is structured (0 = none) */
    uint32_t memory_reference;      /**< Memory address if result is addressable (-1 = not present) */
    FormatOptions format_options;   /**< The request's "format" (hex: VS Code "View as hex") */
} EvaluateCommandContext;

/**
 * @struct FunctionBreakpointCommandContext
 * @brief Context for setFunctionBreakpoints command
 */
typedef struct {
    char **names;                   /**< Array of function names (required) */
    char **conditions;              /**< Array of condition expressions (optional, may be NULL) */
    char **hit_conditions;          /**< Array of hit condition expressions (optional, may be NULL) */
    int count;                      /**< Number of function breakpoints */

    // Results - populated by the command handler
    DAPBreakpoint *breakpoints;     /**< Array of verified breakpoints */
    int breakpoint_count;           /**< Number of breakpoints in array */
} FunctionBreakpointCommandContext;

/**
 * @struct SetVariableCommandContext
 * @brief Context for setVariable command
 */
typedef struct {
    int variables_reference;        /**< The reference of the variable container (required) */
    const char* name;              /**< The name of the variable in the container (required) */
    const char* value;             /**< The value to set (required) */
    const char* format;            /**< Optional formatting hints */
    
    // Results - populated by the command handler
    const char* new_value;         /**< Updated value after setting (optional) */
    const char* type;              /**< Type of the variable (optional) */
    int variables_reference_return;       /**< Reference to children of this variable (if any) <=== TODO: CHECK IF THIS IS CORRECT */
    int named_variables;           /**< Number of named children (optional) */
    int indexed_variables;         /**< Number of indexed children (optional) */
    uint32_t memory_reference;     /**< Memory reference for this variable (if applicable) */
} SetVariableCommandContext;

/**
 * @struct ConsoleEnableContext
 * @brief Context for consoleEnable command (custom)
 */
typedef struct {
    int terminal;               /**< IOX base address (decimal), default 192 (0300 octal) */
    bool enable;                /**< true to enable capture, false to disable */
} ConsoleEnableContext;

/**
 * @struct ConsoleWriteContext
 * @brief Context for consoleWrite command (custom)
 */
typedef struct {
    int terminal;               /**< IOX base address (decimal), default 192 */
    char *input;                /**< String to send as keyboard input */
    bool hex;                   /**< If true, input is hex-encoded bytes */
} ConsoleWriteContext;

/**
 * @struct SymbolListContext
 * @brief Context for symbolList command (custom)
 */
typedef struct {
    /* Response fields - populated by callback */
    DAPSymbol *symbols;         /**< Response array, allocated by callback */
    int symbol_count;           /**< Number of symbols in array */
} SymbolListContext;

/**
 * @struct SetCpuTracingContext
 * @brief Context for setCpuTracing command (custom, RetroCore)
 *
 * The has_* flags signal that the corresponding field was present on the wire,
 * so the implementation callback can leave unspecified settings untouched. The
 * callback applies the request and fills the resp_* fields with the state that
 * is actually in effect afterwards (echoed back to the client).
 */
typedef struct {
    /* Request */
    bool enabled;               /**< Requested master tracing on/off */
    bool has_enabled;           /**< True if "enabled" was provided */
    int ring_capacity;          /**< Requested ring capacity (0 disables) */
    bool has_ring_capacity;     /**< True if "ringCapacity" was provided */
    uint32_t pc_filter;         /**< Requested single-PC filter */
    bool has_pc_filter;         /**< True if "pcFilter" was provided (else: clear filter) */
    /* Response - filled by callback */
    bool resp_enabled;          /**< Tracing enabled now */
    bool resp_ring_enabled;     /**< Ring buffer allocated now */
    int resp_ring_capacity;     /**< Ring capacity now (0 if disabled) */
    bool resp_has_pc_filter;    /**< True if a PC filter is in effect */
    uint32_t resp_pc_filter;    /**< The PC filter in effect (when resp_has_pc_filter) */
} SetCpuTracingContext;

/**
 * @struct GetCpuTraceRingContext
 * @brief Context for getCpuTraceRing command (custom, RetroCore)
 *
 * The callback allocates header (strdup) and the entries[] array (and each
 * entry's op_code_name / text). The protocol handler frees them after building
 * the response.
 */
typedef struct {
    /* Request */
    int max_entries;                       /**< Max most-recent entries to return (0 = all) */
    /* Response - filled by callback */
    char *header;                          /**< Column-layout header line (may be NULL) */
    int ring_capacity;                     /**< Current ring capacity */
    uint64_t total_instructions_executed;  /**< Monotonic retired-instruction counter */
    DAPTraceEntry *entries;                /**< Allocated array of entries (oldest-first) */
    int entry_count;                       /**< Number of entries in the array */
} GetCpuTraceRingContext;

/**
 * @struct SetRadixContext
 * @brief Context for setRadix command (custom): {"radix": "octal" | "decimal" | "hex"}
 */
typedef struct {
    char radix[16];             /**< The radix word as sent, "" when absent */
} SetRadixContext;

/**
 * @typedef DAPCommandCallback
 * @brief Function signature for command implementation callbacks
 * 
 * This is the interface between the DAP protocol handling and the actual debugger implementation.
 * The server calls these callbacks after parsing and validating the DAP protocol messages.
 * The debugger implementation (e.g. mock_server) provides these callbacks to implement the actual debugging functionality.
 * 
 * For initialize command:
 * - Called after protocol-level validation of initialize request
 * - Should set up debugger-specific capabilities and state
 * - Can access parsed client capabilities via server->client_capabilities
 * - Can modify server capabilities response via server->current_command context
 * 
 * @param server The DAP server instance containing command context and state
 * @return 0 on success, non-zero on failure
 */
typedef int (*DAPCommandCallback)(struct DAPServer *server);

/**
 * @struct DebuggerState
 * @brief Information about the current debugger state
 */
typedef struct {
    // Execution state information
    int program_counter;          /**< Current program counter value */
    int source_line;              /**< Current source line */
    int source_column;            /**< Current source column */
    bool has_stopped;             /**< Whether execution has stopped */
    bool configuration_done;      /**< Whether the configuration is done */
    char* stop_reason;            /**< Reason for stopping (if has_stopped is true) */    
    char* stop_description;       /**< Description for stopping (if has_stopped is true) */
    int current_thread_id;        /**< Current thread ID for execution control */

    // Program information
    const char* program_path;     /**< Current program file path */
    const char* source_path;      /**< Current source file path */
    const char* source_name;      /**< Current source file name */
    const char* map_path;         /**< Map file for debugging symbols */
    const char* working_directory;/**< Working directory for the debuggee */
    bool no_debug;                /**< Whether debugging is disabled */
    bool stop_at_entry;           /**< Whether to stop at the entry point */
    uint32_t text_start;          /**< Text segment load address (from -T flag or a.out a_entry) */

    // The program the session debugs, on a machine that runs several programs on the same
    // addresses (interrupt levels, page tables). Read from the launch and attach arguments
    // "programLevel", "programContext" and "programFromFirstStop"; not standard DAP fields
    // (DAP lets a debug adapter add its own launch/attach arguments).
    int program_level;            /**< Level the program runs on (ND-100: PIL); -1 not named */
    int64_t program_context;      /**< Machine value that names the program's address space
                                       (ND-100: the PCR); -1 not named */
    bool program_from_first_stop; /**< Take level and context from the first breakpoint stop */

    // Command line arguments
    char** args;                  /**< Command line arguments array */
    int args_count;               /**< Number of command line arguments */

    // Source search paths for multi-file debugging
    char** source_paths;          /**< Array of directories to search for source files */
    int source_paths_count;       /**< Number of source path entries */

    // User data
    void* user_data;              /**< User-defined data for the current state */
} DebuggerState;

/**
 * @struct DAPServer
 * @brief DAP server context structure
 */
struct DAPServer
{
    DAPServerConfig config;  /**< Server configuration */
    DAPTransport *transport; /**< Transport instance */
    bool is_running;         /**< Indicates if the servers transport layer is active */
    bool is_initialized;     /**< Indicates if the server is initialized */
    bool initialize_answered; /**< The response to the client's initialize is sent: events may follow.
                                   DAP allows no event before it. Reset for every client. */
    bool entry_stop_pending; /**< Send a stopped event with reason "entry" after the response to the
                                  request being handled (a launch or a restart with stopOnEntry) */
    bool stopped_event_sent; /**< The callback being run has sent a stopped event itself */
    bool hide_exception_filters; /**< Offer no exception filters: the implementation stops at none */
    /** Why the callback being run refuses, shown to the client as the error message of the response.
     *  Emptied before every callback; set with dap_server_refuse(). */
    char refusal[256];
    bool attached;           /**< Indicates if the debugger is attached to target */
    char radix_argument[16]; /**< The "radix" argument of the last launch or attach, "" when absent */
    /** Writes a whole number of a frame name (the offset from the routine entry and the address) in the
     *  implementation's radix; NULL keeps the offset decimal and the address octal without a suffix. */
    void (*format_number)(char *out, size_t cap, uint32_t value);
    int sequence;            /**< Current sequence number */


    // Debugging state information structure for storing callback results
    DebuggerState debugger_state;  /**< Current debugger state, updated by callbacks */

    int breakpoint_count;
    DAPBreakpoint *breakpoints;
    int next_breakpoint_id;      /**< Monotonically increasing breakpoint ID counter (DAP spec: stable IDs) */


    // Generic callback array for command implementations. MUST be set up the the DEBUGGER implementation.
    DAPCommandCallback command_callbacks[DAP_CMD_MAX]; /**< Callback functions for command implementation */
    
    // Keep existing command handlers for protocol parsing
    DAPCommandHandler command_handlers[DAP_CMD_MAX]; /**< Command handlers for protocol parsing */
    

    
    // Current command context - set before calling command_callbacks
    struct {
        DAPCommandType type;           /**< Current command type being processed */
        int request_seq;               /**< Request sequence number */
        
        // Command-specific data stored in a union to avoid using cJSON directly
        union {
            StepCommandContext step;                /**< Context for step commands */
            ContinueCommandContext continue_cmd;   /**< Context for continue command */
            BreakpointCommandContext breakpoint;    /**< Context for breakpoint commands */
            InstructionBreakpointCommandContext instruction_breakpoint; /**< Context for instruction breakpoints */
            DataBreakpointInfoCommandContext data_breakpoint_info; /**< Context for dataBreakpointInfo */
            SetDataBreakpointsCommandContext set_data_breakpoints; /**< Context for setDataBreakpoints */
            ExceptionBreakpointCommandContext exception; /**< Context for exception breakpoints */
            LaunchCommandContext launch;            /**< Context for launch command */
            RestartCommandContext restart;          /**< Context for restart command */
            DisconnectCommandContext disconnect;    /**< Context for disconnect command */
            DisassembleCommandContext disassemble;  /**< Context for disassemble command */
            ReadMemoryCommandContext read_memory;   /**< Context for readMemory command */
            WriteMemoryCommandContext write_memory;  /**< Context for writeMemory command */
            ScopesCommandContext scopes;            /**< Context for scopes command */
            VariablesCommandContext variables;       /**< Context for variables command */
            SetVariableCommandContext set_variable; /**< Context for setVariable command */
            EvaluateCommandContext evaluate;        /**< Context for evaluate command */
            FunctionBreakpointCommandContext function_breakpoint; /**< Context for function breakpoints */
            StackTraceCommandContext stack_trace;   /**< Context for stack trace command */
            ConsoleEnableContext console_enable;    /**< Context for consoleEnable command */
            ConsoleWriteContext console_write;      /**< Context for consoleWrite command */
            SymbolListContext symbol_list;          /**< Context for symbolList command */
            SetCpuTracingContext set_cpu_tracing;   /**< Context for setCpuTracing command */
            GetCpuTraceRingContext get_cpu_trace_ring; /**< Context for getCpuTraceRing command */
            SetRadixContext set_radix;              /**< Context for setRadix command */
        } context;
    } current_command;

    // Client capabilities
    DAPClientCapabilities client_capabilities; /**< Capabilities reported by the client */
};

/**
 * @brief Output category enum for dap_server_send_output functions
 * 
 * The category determines how messages are styled and where they're displayed in the client.
 */
typedef enum {
    DAP_OUTPUT_CONSOLE,    // Normal debugger console output (default). Shows in Debug Console.
    DAP_OUTPUT_STDOUT,     // Standard output from the debuggee. Shows in Debug Console (often blue).
    DAP_OUTPUT_STDERR,     // Standard error from the debuggee. Shows in Debug Console (often red).
    DAP_OUTPUT_TELEMETRY,  // Telemetry data. Usually not displayed to users in Debug Console.
    DAP_OUTPUT_IMPORTANT,  // High-visibility output, often highlighted. Shows in Debug Console.
    DAP_OUTPUT_PROGRESS,   // Progress information (often with spinner/indicator). Shows in Debug UI.
    DAP_OUTPUT_LOG         // Log output from debugger itself. Shows in Debug Console (subdued).
} DAPOutputCategory;

/**
 * @brief Create a new DAP server
 * @param config Server configuration
 * @return Server instance, or NULL on failure
 */
DAPServer *dap_server_create(const DAPServerConfig *config);

/**
 * @brief Initialize a DAP server
 * @param server Server instance
 * @param config Server configuration
 * @return 0 on success, non-zero on failure
 */
int dap_server_init(DAPServer *server, const DAPServerConfig *config);

/**
 * @brief Clean up resources used by a DAP server
 * @param server Server instance
 */
void dap_server_cleanup(DAPServer *server);

/**
 * @brief Free the DAP server
 * @param server Server instance
 */
void dap_server_free(DAPServer *server);

/**
 * @brief Start the DAP server and transport layer
 * @param server Server instance
 * @return 0 on success, non-zero on failure
 */
int dap_server_start(DAPServer *server);

/**
 * @brief Stop the DAP server and transport layer
 * @param server Server instance
 * @return 0 on success, non-zero on failure
 */
int dap_server_stop(DAPServer *server);

/**
 * @brief End the current client and go on listening for the next one
 *
 * Closes the client socket only. The listening socket stays open, so a client that
 * connected while this one was being ended is the next one accepted. Stopping and
 * starting the server instead closes the listening socket, and the kernel answers a
 * client waiting in its queue with a reset ("Connection reset by peer").
 *
 * @param server Server instance (transport started)
 * @return 0 on success, -1 when the server or its transport is not started
 */
int dap_server_end_client(DAPServer *server);

/**
 * @brief Refuse the request being handled, from its implementation callback, with a reason the user reads
 * @param server Server instance
 * @param reason Plain text, one sentence
 * @return -1, so that a callback can write: return dap_server_refuse(server, "...");
 */
int dap_server_refuse(DAPServer *server, const char *reason);

/**
 * @brief Read a whole number that a client sent as text
 *
 * 0x1F and 1FH are hex, 17B and 017 octal, 15D and D15 decimal. In hex with 0x in front B and D are
 * digits. Spaces around the number do not matter.
 *
 * @param text The text
 * @param length How many characters of it to read
 * @param bare_base The base of a number with no mark: 10 for what a user types, by the rule of the
 *        protocol; 8 for a text of the adapter's own that holds octal numbers
 * @param out Receives the number
 * @return 0, or -1 when it is not a number or needs more than 32 bits
 */
int dap_parse_number(const char *text, size_t length, unsigned bare_base, uint32_t *out);

/**
 * @brief Take the name of an address space off the front of a text
 *
 * phys: and P:, ispace: and I:, dspace: and D:, virt: and V:.
 *
 * @param text The text
 * @param space Receives the space; DAP_DATA_BP_ADDR_VIRTUAL when none is named
 * @return What comes after the name; the text itself when there is none
 */
const char *dap_take_address_space(const char *text, DAPDataBreakpointAddressSpace *space);

/**
 * @brief Read a memory reference: [space:]address[@level]
 * @param text The reference; the number in any form of dap_parse_number, with no mark decimal
 * @param space Receives the address space
 * @param pil Receives the level 0 to 15, or -1 when none is given
 * @param address Receives the address
 * @return 0, or -1 when it cannot be read
 */
int dap_parse_memory_reference(const char *text, DAPDataBreakpointAddressSpace *space, int8_t *pil,
                               uint32_t *address);

/**
 * @brief Handle an incoming DAP request string
 * @param server Server instance
 * @param request JSON request string
 * @return 0 on success, non-zero on failure
 */
int dap_server_handle_request(DAPServer *server, const char *request);

/**
 * @brief Process a message
 * @param server Server instance
 * @param message Message to process
 * @return 0 on success, non-zero on failure
 */
int dap_server_process_message(DAPServer *server, const char *message);

/**
 * @brief Handle a specific DAP command
 *
 * @param server Server instance
 * @param command Command type to handle
 * @param args_str Arguments for the command as JSON string, or NULL if json_args is provided
 * @param json_args Arguments for the command as cJSON object, or NULL if args_str is provided
 * @param response Response structure to fill
 * @return int 0 on success, non-zero on failure
 */
int dap_server_handle_command(DAPServer *server, DAPCommandType command,
                             const char *args_str, cJSON *json_args, DAPResponse *response);

/**
 * @brief Register a new command handler
 * @param server Server instance
 * @param command_id Command ID
 * @param handler Handler function
 * @return 0 on success, non-zero on failure
 */
int dap_server_register_command(DAPServer *server, int command_id, DAPCommandHandler handler);

/**
 * @brief Send a DAP response to a client request
 * 
 * Creates a properly formatted response object and sends it to the client.
 * This function handles the complete lifecycle of creating and sending the response:
 * 1. Creates the response JSON structure with proper fields
 * 2. Attaches the body to the response
 * 3. Serializes to string and sends via transport
 * 4. Cleans up temporary objects
 *
 * @param server Server instance
 * @param command Command type (must match the originating request)
 * @param sequence Sequence number (unique for each request)
 * @param request_seq Sequence number from the request (must match the originating request)
 * @param success Whether the request was successfully processed
 * @param body Response body as a JSON object
 * @return int 0 on success, -1 on error
 * 
 * @note IMPORTANT: This function takes ownership of the body cJSON object and will free it.
 *       Do not access or free the body after calling this function.
 */
int dap_server_send_response(DAPServer *server, DAPCommandType command, int sequence, int request_seq, bool success, cJSON *body);

/**
 * @brief Send an error response with a human-readable error message
 *
 * Builds a DAP ErrorResponse (success=false) carrying the spec's top-level
 * "message" field and a body.error Message object, so clients can display
 * the actual reason a request was rejected.
 *
 * @param server Server instance
 * @param command Command type (must match the originating request)
 * @param sequence Sequence number (unique for each request)
 * @param request_seq Sequence number from the request (must match the originating request)
 * @param error_message Human-readable error text; NULL falls back to "Command failed"
 * @return int 0 on success, -1 on error
 */
int dap_server_send_error_response(DAPServer *server, DAPCommandType command, int sequence, int request_seq, const char *error_message);


/**
 * @brief Send an event to the client
 * 
 * Creates and sends a DAP event with the specified type and body.
 * Events are asynchronous notifications sent from the debug adapter to the client.
 * This is the preferred method for sending events (uses string-based event types per DAP spec).
 * 
 * @param server Server instance
 * @param event_type Event type as a string (e.g., "initialized", "stopped", "output")
 * @param body Event body as a JSON object (duplicated internally, original not modified)
 * @return 0 on success, non-zero on failure
 * 
 * @note This function duplicates the body object internally, so the caller retains
 *       ownership of the original body and is responsible for freeing it.
 */
int dap_server_send_event(DAPServer *server, const char *event_type, cJSON *body);



/**
 * @brief Send an output event to display console text
 * 
 * Convenience function to send a formatted output event to the client.
 * Used for displaying text in the debug console (stdout, stderr, telemetry, etc.).
 * 
 * @param server Server instance
 * @param category Output category ("console", "stdout", "stderr", or "telemetry")
 * @param output The text content to display
 * @return 0 on success, non-zero on failure
 * 
 * @note This function creates an appropriate JSON body internally with the
 *       category and output text, then uses dap_server_send_event() to send it.
 * 
 * @todo Function is currently declared but not implemented in the codebase.
 */
int dap_server_send_output_event(DAPServer *server, const char *category, const char *output);

/**
 * @brief Send an output message to the debug console
 * 
 * Simplified version of dap_server_send_output_event that uses "console" as the category.
 * Useful for quick debug messages or informational output.
 * 
 * @param server Server instance
 * @param message The message to display in the debug console
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_output(DAPServer *server, const char *message);

/**
 * @brief Send an output event with specified category using enum
 * 
 * Creates and sends an output event using a category specified by the DAPOutputCategory enum.
 * This is a convenience wrapper around dap_server_send_output_event that converts
 * the enum value to the corresponding string.
 * 
 * @param server Server instance
 * @param category Output category from DAPOutputCategory enum
 * @param output The text content to display
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_output_category(DAPServer *server, DAPOutputCategory category, const char *output);
/**
 * @brief Send a stopped event to indicate execution has paused
 * 
 * Convenience function to notify the client that execution has stopped/paused.
 * This is one of the most important events in DAP as it triggers UI updates in the client.
 * 
 * @param server Server instance
 * @param reason Reason for stopping ("step", "breakpoint", "exception", "pause", "entry", etc.)
 * @param description Human-readable description of why execution stopped
 * @return 0 on success, non-zero on failure
 * 
 * @note This creates a properly formatted "stopped" event with thread information
 *       and uses dap_server_send_event() to send it to the client.
 * 
 * @todo Function is currently declared but not implemented in the codebase.
 *       Used directly in launch_wrapper but could be extracted to this utility function.
 */
int dap_server_send_stopped_event(DAPServer *server, const char *reason, const char *description);

/**
 * @brief Send a stopped event with hit breakpoint IDs
 * @param server Server instance
 * @param reason Stop reason string (e.g., "breakpoint", "step")
 * @param description Optional description text
 * @param hit_bp_ids Array of breakpoint IDs that triggered the stop (may be NULL)
 * @param hit_bp_count Number of entries in hit_bp_ids
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_stopped_event_ex(DAPServer *server, const char *reason,
                                      const char *description,
                                      const int *hit_bp_ids, int hit_bp_count);

/**
 * @brief Add a line mapping entry
 * @param server Server instance
 * @param original_line Original line number
 * @param dap_line DAP line number
 * @return 0 on success, non-zero on failure
 */
int dap_server_add_line_mapping(DAPServer *server, int original_line, int dap_line);

/**
 * @brief Convert a program line number to a DAP line number
 * @param server Server instance
 * @param line Program line number
 * @return Corresponding DAP line number, or original line if no mapping found
 */
int dap_server_program_to_dap_line(DAPServer *server, int line);

/**
 * @brief Convert a DAP line number to a program line number
 * @param server Server instance
 * @param line DAP line number
 * @return Corresponding program line number, or original line if no mapping found
 */
int dap_server_dap_to_program_line(DAPServer *server, int line);

/**
 * @brief Add a breakpoint
 * @param server Server instance
 * @param bp Breakpoint to add
 * @return 0 on success, non-zero on failure
 */
int dap_server_add_breakpoint(DAPServer *server, const DAPBreakpoint *bp);

/**
 * @brief Clear all breakpoints
 * @param server Server instance
 */
void dap_server_clear_breakpoints(DAPServer *server);

/**
 * @brief Helper function for initializing command handlers
 * @param server Server instance
 */
void initialize_command_handlers(DAPServer *server);


/**
 * @brief Run the main server loop
 * @param server Server instance
 * @return 0 on success, non-zero on failure
 */
int dap_server_run(DAPServer *server);

/**
 * @brief Get a source line for a memory address
 * @param server Server instance
 * @param address Memory address
 * @return The line number or -1 if not found
 */
int get_line_for_address(DAPServer *server, uint32_t address);

/**
 * @brief Add a line mapping with file and address information
 * @param server Server instance
 * @param file_path Source file path
 * @param line Line number
 * @param address Memory address
 */
void add_line_map(DAPServer *server, const char *file_path, int line, uint32_t address);

/**
 * @brief Send a process event to the client
 * 
 * Creates and sends a process event to notify the client about a process.
 * This is typically sent after initialized event to indicate the debugger
 * has started a new process or attached to an existing one.
 * 
 * @param server Server instance
 * @param name Name of the process
 * @param system_process_id System process ID (0 if not applicable)
 * @param is_local_process Whether the process is local
 * @param start_method How the process was started ("launch", "attach", "attachForSuspendedLaunch")
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_process_event(DAPServer *server, const char *name, int system_process_id, 
                                bool is_local_process, const char *start_method);

/**
 * @brief Send a thread event to the client
 * 
 * Creates and sends a thread event to notify the client about thread status.
 * Used to indicate when a thread has started or exited.
 * 
 * @param server Server instance
 * @param reason The reason for the event ("started" or "exited")
 * @param thread_id The identifier of the thread
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_thread_event(DAPServer *server, const char *reason, int thread_id);


/**
 * @brief Register a command implementation callback
 * @param server Server instance
 * @param command_id Command ID to register the callback for
 * @param callback The implementation callback function
 * @return 0 on success, non-zero on failure
 */
int dap_server_register_command_callback(DAPServer *server, DAPCommandType command_id, DAPCommandCallback callback);

/**
 * @brief Clean up resources used by the current command context
 * 
 * This function should be called after a command and its implementation have completed
 * to free any dynamically allocated memory in the command context.
 * 
 * @param server The DAP server instance
 */
void cleanup_command_context(DAPServer *server);

/**
 * @brief Send a welcome message when a client connects
 */


/**
 * @brief Send a terminated event to the client
 * @param server The DAP server instance
 * @param restart Whether to restart the server
 */
int dap_server_send_terminated_event(DAPServer *server, bool restart);


/**
 * @brief Send an exited event to the client
 * @param server The DAP server instance
 * @param exitCode The exit code of the program
 */
int dap_server_send_exited_event(DAPServer *server, int exitCode);

/**
 * @brief Terminate the DAP server
 * @param server The DAP server instance
 * @param sig The signal to terminate the server with
 */
void dap_server_terminate(DAPServer *server, int sig);


#endif // ND100X_DAP_SERVER_H

