/**
 * @file dap_server.c
 * @brief Server implementation for the DAP library
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <stdarg.h> // For va_list and related functions

#include "dap_server.h"
#include "dap_error.h"
#include "dap_types.h"
#include "dap_transport.h"
#include "dap_protocol.h"
#include <cjson/cJSON.h>
#include "dap_server_cmds.h"

#include "dap_types.h"
#include <cjson/cJSON.h>

DAPServer *dap_server_create(const DAPServerConfig *config)
{
    if (!config)
    {
        return NULL;
    }

    DAPServer *server = calloc(1, sizeof(DAPServer));
    if (!server)
    {
        return NULL;
    }

    if (dap_server_init(server, config) < 0)
    {
        free(server);
        return NULL;
    }

    return server;
}

int dap_server_init(DAPServer *server, const DAPServerConfig *config)
{
    if (!server || !config)
    {
        return -1;
    }

    server->transport = dap_transport_create(&config->transport);
    if (!server->transport)
    {
        return -1;
    }

    // Enable debug logging for the transport
    server->transport->debuglog = true;

    memcpy(&server->config, config, sizeof(DAPServerConfig));
    server->is_initialized = false; // Will be set to true after receiving initialize request
    server->initialize_answered = false; // Will be set when the response to it is sent
    server->is_running = true; // Will be set to false when the transport layer is stopped
    server->attached = false;
    // server->paused = false;
    server->sequence = 0;
    // server->current_thread_id = 0;
    // server->current_line = 0;
    //     server->current_column = 0;
    // server->current_pc = 0;

    // Initialize the debugger state
    memset(&server->debugger_state, 0, sizeof(DebuggerState));

    // Initialize client capabilities with default values
    server->client_capabilities.clientID = NULL;
    server->client_capabilities.clientName = NULL;
    server->client_capabilities.adapterID = NULL;
    server->client_capabilities.locale = NULL;
    server->client_capabilities.pathFormat = NULL;
    server->client_capabilities.linesStartAt1 = true;   // Default to 1-based line numbers
    server->client_capabilities.columnsStartAt1 = true; // Default to 1-based column numbers
    server->client_capabilities.supportsVariableType = false;
    server->client_capabilities.supportsVariablePaging = false;
    server->client_capabilities.supportsRunInTerminalRequest = false;
    server->client_capabilities.supportsMemoryReferences = false;
    server->client_capabilities.supportsProgressReporting = false;
    server->client_capabilities.supportsInvalidatedEvent = false;
    server->client_capabilities.supportsMemoryEvent = false;
    server->client_capabilities.supportsArgsCanBeInterpretedByShell = false;
    server->client_capabilities.supportsStartDebuggingRequest = false;
    server->client_capabilities.supportsANSIStyling = false;

    // Initialize command handlers on server init
    initialize_command_handlers(server);

    // Initialize command callbacks array to NULL
    memset(server->command_callbacks, 0, sizeof(server->command_callbacks));

    // Initialize current command context
    memset(&server->current_command, 0, sizeof(server->current_command));
    server->current_command.type = DAP_CMD_INVALID;

    return 0;
}

/**
 * @brief Start the DAP server
 *
 * @param server Server instance
 * @return int 0 on success, -1 on error
 */
int dap_server_start(DAPServer *server)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }

    if (dap_transport_start(server->transport) < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to start transport");
        return -1;
    }

    server->is_running = true;
    return 0;
}

/**
 * @brief Stop the DAP server
 *
 * @param server Server instance
 * @return int 0 on success, -1 on error
 */
int dap_server_stop(DAPServer *server)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }

    if (dap_transport_stop(server->transport) < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to stop transport");
        return -1;
    }

    server->is_running = false;
    return 0;
}

/**
 * @brief End the current client and go on listening for the next one
 *
 * Only the client socket is closed. Closing the listening socket as well (stop, then
 * start) made the kernel reset a client that had connected in between: nd100x BUGS T3,
 * tests/test_transport_reconnect.c.
 *
 * @param server Server instance
 * @return int 0 on success, -1 on error
 */
int dap_server_end_client(DAPServer *server)
{
    if (!server || !server->transport)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }
    if (dap_transport_close_client(server->transport) < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to close the client");
        return -1;
    }
    server->is_running = true;
    return 0;
}

int dap_server_refuse(DAPServer *server, const char *reason)
{
    if (server && reason)
    {
        snprintf(server->refusal, sizeof(server->refusal), "%s", reason);
    }
    return -1;
}

/**
 * @brief Clean up resources used by a DAP server
 * @param server Server instance
 */
void dap_server_cleanup(DAPServer *server)
{
    if (!server)
        return;

    // Free client capabilities strings
    if (server->client_capabilities.clientID)
    {
        free(server->client_capabilities.clientID);
        server->client_capabilities.clientID = NULL;
    }

    if (server->client_capabilities.clientName)
    {
        free(server->client_capabilities.clientName);
        server->client_capabilities.clientName = NULL;
    }

    if (server->client_capabilities.adapterID)
    {
        free(server->client_capabilities.adapterID);
        server->client_capabilities.adapterID = NULL;
    }

    if (server->client_capabilities.locale)
    {
        free(server->client_capabilities.locale);
        server->client_capabilities.locale = NULL;
    }

    if (server->client_capabilities.pathFormat)
    {
        free(server->client_capabilities.pathFormat);
        server->client_capabilities.pathFormat = NULL;
    }

    if (server->transport)
    {
        dap_transport_free(server->transport);
        server->transport = NULL;
    }

    // Clean up debugger state
    cleanup_debugger_state(server);
}

/**
 * @brief Free the DAP server
 *
 * @param server Server instance
 */
void dap_server_free(DAPServer *server)
{
    if (!server)
        return;

    // Clean up all resources
    dap_server_cleanup(server);

    // Free the server structure itself
    free(server);
}

/**
 * @brief Process a DAP message
 *
 * @param server Server instance
 * @param message Message to process
 * @return int 0 on success, -1 on error
 */
int dap_server_process_message(DAPServer *server, const char *message)
{
    if (!server || !message)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    return dap_server_handle_request(server, message);
}

/**
 * @brief Clean up resources used by the current command context
 *
 * This function should be called after a command and its implementation have completed
 * to free any dynamically allocated memory in the command context.
 *
 * @param server The DAP server instance
 */
void cleanup_command_context(DAPServer *server)
{
    if (!server)
    {
        return;
    }

    // Clean up any resources in the command context based on command type
    switch (server->current_command.type)
    {
    case DAP_CMD_STEP_IN:
    case DAP_CMD_STEP_OUT:
    case DAP_CMD_NEXT:
        // No cleanup needed for step commands now that granularity is an enum
        break;

    case DAP_CMD_SET_BREAKPOINTS:
        // Free source path and name
        if (server->current_command.context.breakpoint.source_path)
        {
            free((void *)server->current_command.context.breakpoint.source_path);
            server->current_command.context.breakpoint.source_path = NULL;
        }
        if (server->current_command.context.breakpoint.source_name)
        {
            free((void *)server->current_command.context.breakpoint.source_name);
            server->current_command.context.breakpoint.source_name = NULL;
        }
        // Free breakpoint arrays
        if (server->current_command.context.breakpoint.breakpoints)
        {
            free_breakpoints_array(server->current_command.context.breakpoint.breakpoints,
                                   server->current_command.context.breakpoint.breakpoint_count);
            server->current_command.context.breakpoint.breakpoints = NULL;
        }
        break;

    case DAP_CMD_SET_EXCEPTION_BREAKPOINTS:
        // Free filter arrays
        free_filter_arrays(server->current_command.context.exception.filters,
                           server->current_command.context.exception.conditions,
                           server->current_command.context.exception.filter_count);
        server->current_command.context.exception.filters = NULL;
        server->current_command.context.exception.conditions = NULL;
        break;

    case DAP_CMD_LAUNCH:
        // Free strings in launch context
        if (server->current_command.context.launch.program_path)
        {
            free((void *)server->current_command.context.launch.program_path);
            server->current_command.context.launch.program_path = NULL;
        }
        if (server->current_command.context.launch.source_path)
        {
            free((void *)server->current_command.context.launch.source_path);
            server->current_command.context.launch.source_path = NULL;
        }
        if (server->current_command.context.launch.map_path)
        {
            free((void *)server->current_command.context.launch.map_path);
            server->current_command.context.launch.map_path = NULL;
        }
        if (server->current_command.context.launch.working_directory)
        {
            free((void *)server->current_command.context.launch.working_directory);
            server->current_command.context.launch.working_directory = NULL;
        }
        // Free command line arguments array
        if (server->current_command.context.launch.args)
        {
            for (int i = 0; i < server->current_command.context.launch.args_count; i++)
            {
                free((void *)server->current_command.context.launch.args[i]);
            }
            free(server->current_command.context.launch.args);
            server->current_command.context.launch.args = NULL;
        }
        // Free source paths array
        if (server->current_command.context.launch.source_paths)
        {
            for (int i = 0; i < server->current_command.context.launch.source_paths_count; i++)
            {
                free((void *)server->current_command.context.launch.source_paths[i]);
            }
            free(server->current_command.context.launch.source_paths);
            server->current_command.context.launch.source_paths = NULL;
        }
        break;

    case DAP_CMD_RESTART:
        // Free restart arguments if present
        if (server->current_command.context.restart.restart_args)
        {
            cJSON_Delete(server->current_command.context.restart.restart_args);
            server->current_command.context.restart.restart_args = NULL;
        }
        break;

    case DAP_CMD_DISASSEMBLE:
        // Free the instructions array
        if (server->current_command.context.disassemble.instructions)
        {
            for (int i = 0; i < server->current_command.context.disassemble.actual_instruction_count; i++)
            {
                DisassembleInstruction *instruction = &server->current_command.context.disassemble.instructions[i];
                if (instruction->instruction)
                {
                    free(instruction->instruction);
                }
                if (instruction->symbol)
                {
                    free(instruction->symbol);
                }
                if (instruction->address)
                {
                    free(instruction->address);
                }
                if (instruction->source_path)
                {
                    free(instruction->source_path);
                }         
            }
            
            free(server->current_command.context.disassemble.instructions);
            server->current_command.context.disassemble.instructions = NULL;
            server->current_command.context.disassemble.actual_instruction_count = 0;
        }

        break;

    case DAP_CMD_READ_MEMORY:
        // No longer need to free memory_reference as it's now a uint32_t
        break;

    case DAP_CMD_WRITE_MEMORY:
        // Only free the data string, memory_reference is now a uint32_t
        if (server->current_command.context.write_memory.data)
        {
            free((void *)server->current_command.context.write_memory.data);
        }
        break;

    case DAP_CMD_VARIABLES:
        // Free variable array if set
        if (server->current_command.context.variables.variable_array)
        {
            free_variable_array(server->current_command.context.variables.variable_array,
                              server->current_command.context.variables.variable_count);
            server->current_command.context.variables.variable_array = NULL;
            server->current_command.context.variables.variable_count = 0;
        }
        break;

    case DAP_CMD_SET_VARIABLE:
        // Free dynamically allocated strings
        if (server->current_command.context.set_variable.name)
        {
            free((void *)server->current_command.context.set_variable.name);
        }
        if (server->current_command.context.set_variable.value)
        {
            free((void *)server->current_command.context.set_variable.value);
        }
        if (server->current_command.context.set_variable.format)
        {
            free((void *)server->current_command.context.set_variable.format);
        }
        break;

    case DAP_CMD_STACK_TRACE:
        // Free the frame name if allocated by the callback
        if (server->current_command.context.stack_trace.frames)
        {
            // Free each frame in the array
            for (int i = 0; i < server->current_command.context.stack_trace.frame_count; i++)
            {
                DAPStackFrame *frame = &server->current_command.context.stack_trace.frames[i];

                // Free dynamically allocated strings
                if (frame->name)
                {
                    free(frame->name);
                }

                if (frame->source_path)
                {
                    free(frame->source_path);
                }

                if (frame->source_name)
                {
                    free(frame->source_name);
                }

                if (frame->module_id)
                {
                    free(frame->module_id);
                }
            }

            // Free the array itself
            free(server->current_command.context.stack_trace.frames);
            server->current_command.context.stack_trace.frames = NULL;
            server->current_command.context.stack_trace.frame_count = 0;
            server->current_command.context.stack_trace.total_frames = 0;
        }
        break;

    case DAP_CMD_EVALUATE:
        if (server->current_command.context.evaluate.expression)
        {
            free((void *)server->current_command.context.evaluate.expression);
            server->current_command.context.evaluate.expression = NULL;
        }
        if (server->current_command.context.evaluate.context)
        {
            free((void *)server->current_command.context.evaluate.context);
            server->current_command.context.evaluate.context = NULL;
        }
        if (server->current_command.context.evaluate.result)
        {
            free((void *)server->current_command.context.evaluate.result);
            server->current_command.context.evaluate.result = NULL;
        }
        if (server->current_command.context.evaluate.type)
        {
            free((void *)server->current_command.context.evaluate.type);
            server->current_command.context.evaluate.type = NULL;
        }
        break;

    case DAP_CMD_SET_FUNCTION_BREAKPOINTS:
        if (server->current_command.context.function_breakpoint.names)
        {
            for (int i = 0; i < server->current_command.context.function_breakpoint.count; i++)
            {
                free(server->current_command.context.function_breakpoint.names[i]);
                if (server->current_command.context.function_breakpoint.conditions &&
                    server->current_command.context.function_breakpoint.conditions[i])
                    free(server->current_command.context.function_breakpoint.conditions[i]);
                if (server->current_command.context.function_breakpoint.hit_conditions &&
                    server->current_command.context.function_breakpoint.hit_conditions[i])
                    free(server->current_command.context.function_breakpoint.hit_conditions[i]);
            }
            free(server->current_command.context.function_breakpoint.names);
            free(server->current_command.context.function_breakpoint.conditions);
            free(server->current_command.context.function_breakpoint.hit_conditions);
        }
        if (server->current_command.context.function_breakpoint.breakpoints)
        {
            free(server->current_command.context.function_breakpoint.breakpoints);
            server->current_command.context.function_breakpoint.breakpoints = NULL;
        }
        break;

    case DAP_CMD_CONSOLE_WRITE:
        if (server->current_command.context.console_write.input)
        {
            free(server->current_command.context.console_write.input);
            server->current_command.context.console_write.input = NULL;
        }
        break;

    case DAP_CMD_SYMBOL_LIST:
        if (server->current_command.context.symbol_list.symbols)
        {
            DAPSymbol *syms = server->current_command.context.symbol_list.symbols;
            int count = server->current_command.context.symbol_list.symbol_count;
            for (int i = 0; i < count; i++)
            {
                free(syms[i].name);
                free(syms[i].type);
                if (syms[i].source_path)
                    free(syms[i].source_path);
            }
            free(syms);
            server->current_command.context.symbol_list.symbols = NULL;
            server->current_command.context.symbol_list.symbol_count = 0;
        }
        break;

    default:
        // No cleanup needed for other command types
        break;
    }

    // Reset the command type to invalid to indicate context is clean
    server->current_command.type = DAP_CMD_INVALID;
}

/**
 * @brief Handle a specific DAP command by calling the appropriate handler
 *
 * @param server Server instance
 * @param command Command type to handle
 * @param args_str Arguments for the command as JSON string, or NULL if json_args is provided
 * @param json_args Arguments for the command as cJSON object, or NULL if args_str is provided
 * @param response Response structure to fill
 * @return int 0 on success, non-zero on failure
 */
int dap_server_handle_command(DAPServer *server, DAPCommandType command,
                              const char *args_str, cJSON *json_args, DAPResponse *response)
{
    if (!response || !server)
    {
        return -1;
    }

    DAP_SERVER_DEBUG_LOG("Handling command: %d %s", (int)command, get_command_string(command));

    // Convert args string to cJSON if needed
    if (!json_args && args_str)
    {
        json_args = cJSON_Parse(args_str);

        if (!json_args)
        {
            response->success = false;
            response->error_message = strdup("Failed to parse arguments");
            return -1;
        }
    }

    // Log the JSON arguments if available
    if (json_args)
    {
        char *args_json_str = cJSON_Print(json_args);
        if (args_json_str)
        {
            DAP_SERVER_DEBUG_LOG("Command arguments: %s", args_json_str);
            free(args_json_str);
        }
    }

    // Initialize response
    response->success = false;
    response->error_message = NULL;
    response->data = NULL;

    // Every command starts with an empty context. The context is a union shared by all
    // commands, and a handler fills only its own member (launch fills none: its arguments go
    // to debugger_state). cleanup_command_context() frees the pointers of the member of the
    // command type, so a member left as the previous command wrote it was freed a second
    // time, or freed as pointers it never held: launch sent after other commands on a
    // running machine crashed (signal 11 in cleanup_command_context).
    memset(&server->current_command.context, 0, sizeof(server->current_command.context));

    // Store command information for callbacks to access
    server->current_command.type = command;
    server->current_command.request_seq = response->request_seq;

    // Call protocol-level handler if available
    DAPCommandHandler command_handler = NULL;
    if (command >= 0 && command < DAP_CMD_MAX)
    {
        command_handler = server->command_handlers[command];
    }

    int result = -1;
    if (command_handler)
    {
        result = command_handler(server, json_args, response);
    }
    else
    {
        response->success = false;
        response->error_message = strdup("Unsupported command");
        result = -1;
    }

    // Always free the JSON args, whether from args_str or passed in
    // This simplifies memory management by having this function take ownership
    if (json_args)
    {
        cJSON_Delete(json_args);
    }

    // Clean up command context resources
    cleanup_command_context(server);

    return result;
}

/**
 * @brief Handle an incoming DAP request string
 *
 * @param server Server instance
 * @param request JSON request string
 * @return int 0 on success, -1 on error
 */
static void dap_server_send_welcome_message(DAPServer *server);

int dap_server_handle_request(DAPServer *server, const char *request)
{
    if (!server || !request)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // Parse message
    DAPMessageType type;
    DAPCommandType command;
    int request_seq;
    cJSON *content = NULL;

    if (dap_parse_message(request, &type, &command, &request_seq, &content) < 0)
    {
        return -1;
    }

    if (type != DAP_MESSAGE_REQUEST)
    {
        DAP_SERVER_DEBUG_LOG("Received message is not a request: type=%d", type);
        cJSON_Delete(content);
        return -1;
    }

    // Handle request
    DAPResponse response = {0};

    // Store the request's sequence number in the response structure
    response.request_seq = request_seq;
    response.sequence = server->sequence++;
    // Call the appropriate command handler - dap_server_handle_command takes ownership of content
    // It will free content when done, so we don't need to free it here
    int result = dap_server_handle_command(server, command, NULL, content, &response);

    // Send the response with the same command type as the request
    if (result >= 0)
    {
        if (!response.success)
        {
            // Handler completed but reported failure: surface its error message
            // to the client instead of a bare success=false.
            dap_server_send_error_response(server, command, response.sequence, request_seq,
                                           response.error_message);
        }
        else
        {
            cJSON *response_body = response.data ? cJSON_Parse(response.data) : cJSON_CreateObject();
            dap_server_send_response(server, command, response.sequence, request_seq, response.success, response_body);
            // cJSON_Delete(response_body); (double free)
        }

        // If this was an initialize request and it was successful, send the 'initialized' event
        if (command == DAP_CMD_INITIALIZE && response.success)
        {
            server->initialize_answered = true; // from here on events may be sent
            cJSON *event_body = cJSON_CreateObject();
            if (event_body)
            {
                // dap_server_send_event takes ownership of event_body and will free it
                dap_server_send_event(server, "initialized", event_body);
                // Don't delete event_body here - it's owned by dap_server_send_event

                // DEBUG, HACK!!
                // Send process event and thread event after initialized event
                // These events help clients proceed with the debug session
                // dap_server_send_thread_event(server, "started", 1);
                // dap_server_send_process_event(server, "nd100x DAP", 1, true, "launch");
            }
            // Send a welcome message to the client. Not when it connects: no event may come before
            // the response to initialize.
            dap_server_send_welcome_message(server);
        }
    } else {
        // If the command failed, send an error response carrying the handler's
        // error message (previously the message was dropped and clients only
        // saw an opaque success=false, rendered as "Unknown error").
        dap_server_send_error_response(server, command, response.sequence, request_seq,
                                       response.error_message);
    }

    // The stop at the entry of a launched program: once, and after the response
    if (server->entry_stop_pending)
    {
        server->entry_stop_pending = false;
        if (result >= 0 && response.success)
        {
            dap_server_send_stopped_event(server, "entry", "Stopped at program entry");
        }
    }

    // Clean up response
    if (response.error_message)
    {
        free(response.error_message);
    }
    if (response.data)
    {
        free(response.data);
    }

    return result;
}

/**
 * @brief Send an event to the client with a string event type
 *
 * Creates a properly formatted DAP event and sends it to the client.
 * Events are asynchronous notifications that can be sent at any time
 * to inform the client about state changes or other information.
 *
 * This function:
 * 1. Creates a new event JSON structure
 * 2. Sets the common fields (type="event", event=event_type)
 * 3. Assigns a sequence number from the server
 * 4. Adds the provided body to the event
 * 5. Serializes and sends via transport
 *
 * @param server Server instance
 * @param event_type Event type as string (e.g., "initialized", "stopped", "output")
 * @param body Event body (JSON object) containing event-specific data
 * @return 0 on success, non-zero on failure
 *
 * @note IMPORTANT: This function TAKES OWNERSHIP of the provided body.
 *       The caller should not access or free the body after calling this function.
 *       The body will be freed by this function when the event is deleted.
 */
int dap_server_send_event(DAPServer *server, const char *event_type, cJSON *body)
{
    if (!server || !event_type)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // No event may be sent before the response to initialize: there is nobody yet to send it to
    if (!server->initialize_answered)
    {
        cJSON_Delete(body);
        dap_error_set(DAP_ERROR_TRANSPORT, "No client has initialized");
        return -1;
    }

    // Create event object
    cJSON *event = cJSON_CreateObject();
    if (!event)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to create event object");
        return -1;
    }

    // Add common fields
    cJSON_AddStringToObject(event, "type", "event");
    cJSON_AddNumberToObject(event, "seq", server->sequence++);
    cJSON_AddStringToObject(event, "event", event_type);

    // Add body if provided - take ownership of body parameter
    if (body)
    {
        // Add a reference to body rather than duplicating it
        cJSON_AddItemToObject(event, "body", body);
    }
    else
    {
        cJSON_AddObjectToObject(event, "body");
    }

    // Convert to string and send
    char *event_str = cJSON_PrintUnformatted(event);
    cJSON_Delete(event); // This will also free the body since we added the reference above

    if (!event_str)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to convert event to string");
        return -1;
    }

    // Only output may be left out when the client does not read; every other event must arrive
    const int sent = strcmp(event_type, "output") == 0
                         ? dap_transport_send_output(server->transport, event_str)
                         : dap_transport_send(server->transport, event_str);
    if (sent < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to send event");
        free(event_str);
        return -1;
    }

    free(event_str);
    return 0;
}

/**
 * @brief Initialize the command handlers array in the server struct
 * @param server Server instance to initialize handlers for
 */
void initialize_command_handlers(DAPServer *server)
{
    // Clear the array first
    memset(server->command_handlers, 0, sizeof(server->command_handlers));

    // Also clear the command callbacks array
    memset(server->command_callbacks, 0, sizeof(server->command_callbacks));

    // Set up the handlers for each command type - explicitly listing all handlers
    // for better documentation and maintainability
    server->command_handlers[DAP_CMD_INITIALIZE] = &handle_initialize;
    server->command_handlers[DAP_CMD_LAUNCH] = &handle_launch;
    server->command_handlers[DAP_CMD_ATTACH] = &handle_attach;
    server->command_handlers[DAP_CMD_DISCONNECT] = &handle_disconnect;
    server->command_handlers[DAP_CMD_TERMINATE] = &handle_terminate;
    server->command_handlers[DAP_CMD_RESTART] = &handle_restart;
    server->command_handlers[DAP_CMD_SET_BREAKPOINTS] = &handle_set_breakpoints;
    server->command_handlers[DAP_CMD_CLEAR_BREAKPOINTS] = NULL;        // Not implemented
    server->command_handlers[DAP_CMD_SET_FUNCTION_BREAKPOINTS] = &handle_set_function_breakpoints;
    server->command_handlers[DAP_CMD_SET_EXCEPTION_BREAKPOINTS] = &handle_set_exception_breakpoints;
    server->command_handlers[DAP_CMD_CONTINUE] = &handle_continue;
    server->command_handlers[DAP_CMD_NEXT] = &handle_next;
    server->command_handlers[DAP_CMD_STEP_IN] = &handle_step_in;
    server->command_handlers[DAP_CMD_STEP_OUT] = &handle_step_out;
    server->command_handlers[DAP_CMD_PAUSE] = &handle_pause;
    server->command_handlers[DAP_CMD_STACK_TRACE] = &handle_stack_trace;
    server->command_handlers[DAP_CMD_SCOPES] = &handle_scopes;
    server->command_handlers[DAP_CMD_VARIABLES] = &handle_variables;
    server->command_handlers[DAP_CMD_SET_VARIABLE] = &handle_set_variable;
    server->command_handlers[DAP_CMD_SOURCE] = &handle_source;
    server->command_handlers[DAP_CMD_THREADS] = &handle_threads;
    server->command_handlers[DAP_CMD_EVALUATE] = &handle_evaluate;
    server->command_handlers[DAP_CMD_SET_EXPRESSION] = NULL; // Not implemented
    server->command_handlers[DAP_CMD_LOADED_SOURCES] = NULL; // not implemented
    server->command_handlers[DAP_CMD_READ_MEMORY] = &handle_read_memory;
    server->command_handlers[DAP_CMD_WRITE_MEMORY] = &handle_write_memory;
    server->command_handlers[DAP_CMD_DISASSEMBLE] = &handle_disassemble;
    server->command_handlers[DAP_CMD_CANCEL] = NULL; // Not implemented
    server->command_handlers[DAP_CMD_CONFIGURATION_DONE] = &handle_configuration_done;
    server->command_handlers[DAP_CMD_TERMINATE_THREADS] = NULL;           // Not implemented
    server->command_handlers[DAP_CMD_COMPLETIONS] = NULL;                 // Not implemented
    server->command_handlers[DAP_CMD_EXCEPTION_INFO] = NULL;              // Not implemented
    server->command_handlers[DAP_CMD_DATA_BREAKPOINT_INFO] = &handle_data_breakpoint_info;
    server->command_handlers[DAP_CMD_SET_DATA_BREAKPOINTS] = &handle_set_data_breakpoints;
    server->command_handlers[DAP_CMD_SET_INSTRUCTION_BREAKPOINTS] = &handle_set_instruction_breakpoints;
    server->command_handlers[DAP_CMD_MODULES] = NULL;                     // Not implemented
    server->command_handlers[DAP_CMD_STEP_BACK] = NULL;                   // Not implemented
    server->command_handlers[DAP_CMD_REVERSE_CONTINUE] = NULL;            // Not implemented
    server->command_handlers[DAP_CMD_RESTART_FRAME] = NULL;               // Not implemented
    server->command_handlers[DAP_CMD_GOTO] = NULL;                        // Not implemented
    server->command_handlers[DAP_CMD_SET_EXCEPTION_FILTERS] = NULL;       // Not implemented
    server->command_handlers[DAP_CMD_CONSOLE_ENABLE] = &handle_console_enable;
    server->command_handlers[DAP_CMD_CONSOLE_WRITE] = &handle_console_write;
    server->command_handlers[DAP_CMD_SYMBOL_LIST] = &handle_symbol_list;
    server->command_handlers[DAP_CMD_SET_CPU_TRACING] = &handle_set_cpu_tracing;       // custom (RetroCore)
    server->command_handlers[DAP_CMD_GET_CPU_TRACE_RING] = &handle_get_cpu_trace_ring; // custom (RetroCore)
    server->command_handlers[DAP_CMD_SET_RADIX] = &handle_set_radix;                   // custom (ND emulators)
}

/**
 * @brief Register a command implementation callback
 * @param server Server instance
 * @param command_id Command ID to register the callback for
 * @param callback The implementation callback function
 * @return 0 on success, non-zero on failure
 */
int dap_server_register_command_callback(DAPServer *server, DAPCommandType command_id, DAPCommandCallback callback)
{
    if (!server || command_id < 0 || command_id >= DAP_CMD_MAX)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // The key principle of memory management in the DAP server for callbacks are:
    //
    // Each function is responsible for cleaning up its own allocations
    // Callbacks only read data, they never free or take ownership
    // Memory is always freed whether callbacks succeed or fail
    // Helper functions for cleaning up complex data structures
    // This consistent approach will prevent memory leaks and ensure clear ownership boundaries between the DAP server and the mock debugger implementation.

    server->command_callbacks[command_id] = callback;
    return 0;
}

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
int dap_server_send_response(DAPServer *server, DAPCommandType command,
                             int sequence, int request_seq, bool success, cJSON *body)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }

    cJSON *response = dap_create_response(command, sequence, request_seq, success, body);
    if (!response)
    {
        return -1;
    }

    char *response_str = cJSON_PrintUnformatted(response);
    cJSON_Delete(response);

    if (!response_str)
    {
        return -1;
    }

    // Log the full response content
    // DAP_SERVER_DEBUG_LOG("Sending response: %s", response_str);

    if (dap_transport_send(server->transport, response_str) < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to send response");
        free(response_str);
        return -1;
    }

    free(response_str);
    return 0;
}

/**
 * @brief Send an error response carrying a human-readable error message
 *
 * Builds a DAP ErrorResponse: success=false with the spec's top-level
 * "message" field and a body.error Message object, so clients can show the
 * actual reason a request was rejected instead of a generic failure.
 *
 * @param server Server instance
 * @param command Command type the response is for
 * @param sequence Response sequence number
 * @param request_seq Sequence number of the request being answered
 * @param error_message Human-readable error text (may be NULL)
 * @return int 0 on success, -1 on error
 */
int dap_server_send_error_response(DAPServer *server, DAPCommandType command,
                                   int sequence, int request_seq,
                                   const char *error_message)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }

    const char *message = error_message ? error_message : "Command failed";

    cJSON *response = cJSON_CreateObject();
    if (!response)
    {
        return -1;
    }

    cJSON_AddStringToObject(response, "type", "response");
    cJSON_AddNumberToObject(response, "seq", sequence);
    cJSON_AddNumberToObject(response, "request_seq", request_seq);
    cJSON_AddStringToObject(response, "command", get_command_string(command));
    cJSON_AddBoolToObject(response, "success", false);
    cJSON_AddStringToObject(response, "message", message);

    cJSON *body = cJSON_CreateObject();
    if (body)
    {
        cJSON *error_obj = cJSON_CreateObject();
        if (error_obj)
        {
            cJSON_AddNumberToObject(error_obj, "id", (int)command);
            cJSON_AddStringToObject(error_obj, "format", message);
            cJSON_AddItemToObject(body, "error", error_obj);
        }
        cJSON_AddItemToObject(response, "body", body);
    }

    char *response_str = cJSON_PrintUnformatted(response);
    cJSON_Delete(response);

    if (!response_str)
    {
        return -1;
    }

    if (dap_transport_send(server->transport, response_str) < 0)
    {
        dap_error_set(DAP_ERROR_TRANSPORT, "Failed to send response");
        free(response_str);
        return -1;
    }

    free(response_str);
    return 0;
}

/**
 * @brief Send a welcome message when a client connects
 *
 * @param server The DAP server instance
 */
static void dap_server_send_welcome_message(DAPServer *server)
{
    if (!server)
    {
        return;
    }

    // Send an important welcome message
    dap_server_send_output_category(server, DAP_OUTPUT_IMPORTANT, "Connected to DAP debugger\n");
}

/// @brief Program exiting, we need to send a terminated event to the client and end the DAP adapter
/// @param server
/// @param exit_code
void dap_server_terminate(DAPServer *server, int exit_code)
{

    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return;
    }

    if (dap_transport_is_connected(server->transport))
    {
        // Send exited event to the client
        dap_server_send_exited_event(server, exit_code);

        // Send a terminated event to the client
        dap_server_send_terminated_event(server, false);

        // Sleep for 100 ms to allow the client to process the events
        usleep(100000);
    }

    // Stop the server
    dap_server_stop(server);
}

/**
 * @brief Run the DAP server main loop
 *
 * @param server Server instance
 * @return int 0 on success, -1 on error
 */
int dap_server_run(DAPServer *server)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid server");
        return -1;
    }

    // If the transport is not connected, accept a new connection
    if (server->transport->client_fd <= 0)
    {
        if (dap_transport_accept(server->transport) < 0)
        {
            // Not yet connected, wait for a connection
            usleep(10000); // Sleep 10ms
            return 0;
        }

        // A new client: its session starts with its own initialize and configurationDone
        server->is_initialized = false;
        server->initialize_answered = false;
        server->entry_stop_pending = false;
        server->debugger_state.configuration_done = false;
    }

    // Output that was left out because the client did not read is told of when it reads again
    unsigned long left_out = dap_transport_take_left_out(server->transport);
    if (left_out > 0)
    {
        char note[96];
        snprintf(note, sizeof(note), "%lu output messages left out: the client did not read them\n", left_out);
        dap_server_send_output_category(server, DAP_OUTPUT_IMPORTANT, note);
    }

    // A client that sends requests and does not read the answers gets no more of them handled until
    // it does: the queue to it stays bounded and no answer is left out.
    if (dap_transport_has_failed(server->transport))
    {
        server->is_running = false; // the client is gone
        return 0;
    }
    if (dap_transport_is_full(server->transport))
    {
        return 0;
    }

    // Try to receive a message from the client and process it
    char *message = NULL;
    int result = dap_transport_receive(server->transport, &message);
    if (result < 0)
    {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
        {
            server->is_running = false; // Transport is not connected anymore, stop the server
        }
        return 0;
    }
    else
    {
        if (message)
        {
            dap_server_process_message(server, message);
            free(message);
        }
    }

    // Check if the CPU has events to process (use callback if provided)
    DAPCommandCallback check_cpu_event = server->command_callbacks[DAP_CHECK_CPU_EVENTS];
    if (check_cpu_event && server->initialize_answered)
    {
        check_cpu_event(server);
    }

    return 0;
}

/**
 * @brief Send an output event to display text in the debug console
 *
 * Creates and sends a properly formatted DAP output event to the client.
 * Output events are used to show text in the debug console of the IDE.
 *
 * @param server Server instance
 * @param category Output category ("console", "stdout", "stderr", or "telemetry")
 * @param output The text content to display
 * @return 0 on success, non-zero on failure
 */
int dap_server_send_output_event(DAPServer *server, const char *category, const char *output)
{
    if (!server || !output)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // Default category if not provided
    if (!category)
    {
        category = "console";
    }

    // Create output event body
    cJSON *body = cJSON_CreateObject();
    if (!body)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to create output event body");
        return -1;
    }

    // Add category and output to body
    cJSON_AddStringToObject(body, "category", category);
    cJSON_AddStringToObject(body, "output", output);

    // Send output event (function takes ownership of body)
    int result = dap_server_send_event(server, "output", body);

    return result;
}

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
int dap_server_send_output(DAPServer *server, const char *message)
{
    return dap_server_send_output_event(server, "console", message);
}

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
int dap_server_send_output_category(DAPServer *server, DAPOutputCategory category, const char *output)
{
    if (!server || !output)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // Convert enum to string category
    const char *category_str = NULL;
    switch (category)
    {
    case DAP_OUTPUT_CONSOLE:
        category_str = "console";
        break;
    case DAP_OUTPUT_STDOUT:
        category_str = "stdout";
        break;
    case DAP_OUTPUT_STDERR:
        category_str = "stderr";
        break;
    case DAP_OUTPUT_TELEMETRY:
        category_str = "telemetry";
        break;
    case DAP_OUTPUT_IMPORTANT:
        category_str = "important";
        break;
    case DAP_OUTPUT_PROGRESS:
        category_str = "progress";
        break;
    case DAP_OUTPUT_LOG:
        category_str = "log";
        break;
    default:
        category_str = "console"; // Default to console for unknown values
        break;
    }

    return dap_server_send_output_event(server, category_str, output);
}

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
                                  bool is_local_process, const char *start_method)
{
    if (!server || !name || !start_method)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // Create process event body
    cJSON *body = cJSON_CreateObject();
    if (!body)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to create process event body");
        return -1;
    }

    // Add required fields
    cJSON_AddStringToObject(body, "name", name);
    cJSON_AddNumberToObject(body, "systemProcessId", system_process_id);
    cJSON_AddBoolToObject(body, "isLocalProcess", is_local_process);
    cJSON_AddStringToObject(body, "startMethod", start_method);

    // Send the process event (function takes ownership of body)
    return dap_server_send_event(server, "process", body);
}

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
int dap_server_send_thread_event(DAPServer *server, const char *reason, int thread_id)
{
    if (!server || !reason)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    // Create thread event body
    cJSON *body = cJSON_CreateObject();
    if (!body)
    {
        dap_error_set(DAP_ERROR_MEMORY, "Failed to create thread event body");
        return -1;
    }

    // Add required fields - the thread event requires both reason and threadId
    cJSON_AddStringToObject(body, "reason", reason);
    cJSON_AddNumberToObject(body, "threadId", thread_id);

    // Send the thread event (function takes ownership of body)
    return dap_server_send_event(server, "thread", body);
}

int dap_server_send_stopped_event_ex(DAPServer *server, const char *reason,
                                      const char *description,
                                      const int *hit_bp_ids, int hit_bp_count)
{
    if (!server || !reason)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    cJSON *event_body = cJSON_CreateObject();
    if (event_body)
    {
        cJSON_AddNumberToObject(event_body, "threadId", server->debugger_state.current_thread_id);

        // REQUIRED by the spec
        cJSON_AddStringToObject(event_body, "reason", reason);

        if (description)
        {
            cJSON_AddStringToObject(event_body, "description", description);
        }

        // Single-threaded emulator: all threads are always stopped together
        cJSON_AddBoolToObject(event_body, "allThreadsStopped", true);

        // Include hit breakpoint IDs when stopping at a breakpoint
        if (hit_bp_ids && hit_bp_count > 0)
        {
            cJSON *ids_array = cJSON_CreateIntArray(hit_bp_ids, hit_bp_count);
            if (ids_array)
            {
                cJSON_AddItemToObject(event_body, "hitBreakpointIds", ids_array);
            }
        }

        // Send the event
        if (dap_server_send_event(server, "stopped", event_body) != 0)
        {
            return -1; // the caller keeps its stop and tells of it later
        }
        server->stopped_event_sent = true;

        return 0;
    }

    return -1;
}

int dap_server_send_stopped_event(DAPServer *server, const char *reason, const char *description)
{
    return dap_server_send_stopped_event_ex(server, reason, description, NULL, 0);
}

/// @brief Send a terminated event to the client
/// @param server
/// @param restart
/// @return 0 if successful, -1 if error
/// @details This function sends a terminated event to the client.
/// The event is used to notify the client that the program has terminated.
/// The restart parameter is a boolean that indicates whether the program should be restarted.
int dap_server_send_terminated_event(DAPServer *server, bool restart)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    cJSON *event_body = cJSON_CreateObject();
    if (event_body)
    {

        cJSON_AddBoolToObject(event_body, "restart", restart);

        // Send the event
        dap_server_send_event(server, "terminated", event_body);

        return 0;
    }

    return -1;
}

/// @brief Send an exited event to the client
/// @param server
/// @param exitCode
/// @return 0 if successful, -1 if error
/// @details This function sends an exited event to the client.
/// The event is used to notify the client that the program has exited.
/// The exitCode parameter is the exit code of the program.
int dap_server_send_exited_event(DAPServer *server, int exitCode)
{
    if (!server)
    {
        dap_error_set(DAP_ERROR_INVALID_ARG, "Invalid arguments");
        return -1;
    }

    cJSON *event_body = cJSON_CreateObject();
    if (event_body)
    {

        cJSON_AddNumberToObject(event_body, "exitCode", exitCode);

        // Send the event
        dap_server_send_event(server, "exited", event_body);

        return 0;
    }

    return -1;
}

/**
 * @brief Clean up resources used by the debugger state
 *
 * This function handles the cleanup of all dynamically allocated memory
 * in the debugger_state structure. It should be called during server shutdown.
 *
 * @param server The DAP server instance
 */
void cleanup_debugger_state(DAPServer *server)
{
    if (!server)
        return;

// Helper macro to safely free pointers with valid memory address check
#define SAFE_FREE(ptr)                                                                            \
    do                                                                                            \
    {                                                                                             \
        if (ptr)                                                                                  \
        {                                                                                         \
            DAP_SERVER_DEBUG_LOG("Freeing debugger state pointer %s at %p", #ptr, (void *)(ptr)); \
            free((void *)(ptr));                                                                  \
            (ptr) = NULL;                                                                         \
        }                                                                                         \
    } while (0)

    // Free all dynamically allocated strings
    SAFE_FREE(server->debugger_state.program_path);
    SAFE_FREE(server->debugger_state.source_path);
    SAFE_FREE(server->debugger_state.map_path);
    SAFE_FREE(server->debugger_state.working_directory);
    SAFE_FREE(server->debugger_state.stop_reason);
    SAFE_FREE(server->debugger_state.stop_description);

    // Free command line arguments array if it exists
    if (server->debugger_state.args)
    {
        for (int i = 0; i < server->debugger_state.args_count; i++)
        {
            SAFE_FREE(server->debugger_state.args[i]);
        }
        free(server->debugger_state.args);
        server->debugger_state.args = NULL;
        server->debugger_state.args_count = 0;
    }

    // Free source paths array if it exists
    if (server->debugger_state.source_paths)
    {
        for (int i = 0; i < server->debugger_state.source_paths_count; i++)
        {
            SAFE_FREE(server->debugger_state.source_paths[i]);
        }
        free(server->debugger_state.source_paths);
        server->debugger_state.source_paths = NULL;
        server->debugger_state.source_paths_count = 0;
    }

    // Free any user data if a cleanup function was provided
    if (server->debugger_state.user_data)
    {
        // If a custom cleanup function exists, it could be called here
        // For now, we're just nulling it out as we don't know how to free it
        server->debugger_state.user_data = NULL;
    }

    // Reset other state fields to default values
    server->debugger_state.program_counter = 0;
    server->debugger_state.source_line = 0;
    server->debugger_state.source_column = 0;
    server->debugger_state.current_thread_id = 0;
    server->debugger_state.has_stopped = false;
    server->debugger_state.no_debug = false;
    server->debugger_state.stop_at_entry = false;

#undef SAFE_FREE
}
