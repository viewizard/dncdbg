# =============================================================================
# Unit tests (GoogleTest)
# =============================================================================

# clang-tidy for unit-tests build only (src/CMakeLists.txt does the same for the dncdbg build)
if(CLANG_TIDY)
    set(CMAKE_CXX_CLANG_TIDY "clang-tidy")
    set(CMAKE_OBJCXX_CLANG_TIDY "clang-tidy")
endif()

# The sources under test are compiled directly into the test executable, so
# they are listed here the same way as in src/CMakeLists.txt.
set(DNCDBG_UNIT_TEST_SOURCES
    ${PROJECT_SOURCE_DIR}/src/buildinfo.cpp
    ${PROJECT_SOURCE_DIR}/src/config/config.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoint_break.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoint_entry.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_exception.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_function.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_source.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/internal_helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/callbacksqueue.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/debuginfo.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalexec.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalresolver.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalwaiter.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/formatspecifier.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/metadata.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/systemtypes.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/textwitheval.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/typeproxy.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/value.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evaluation.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/primitivetypes/binaryoperators.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/primitivetypes/cast.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/primitivetypes/types.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/primitivetypes/unaryoperators.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_elementaccess.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_invocation.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_literals.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_names.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_operators.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/internal_helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/run.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/stackmachine.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_extensionmethods.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_generatedclassfields.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_indexers.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_members.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_methods.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_stackvars.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/frames.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/goto.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/managedcallback.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/manageddebugger.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/stepper_async.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/stepper_simple.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/steppers.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/threads.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/valueprint.cpp
    ${PROJECT_SOURCE_DIR}/src/debugger/variables.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/asyncinfo.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/debuginfo.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/debugsources.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/pdbreader.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/sourcefilemap.cpp
    ${PROJECT_SOURCE_DIR}/src/debuginfo/sourcereference.cpp
    ${PROJECT_SOURCE_DIR}/src/expressionparser/helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/expressionparser/parser.cpp
    ${PROJECT_SOURCE_DIR}/src/main.cpp
    ${PROJECT_SOURCE_DIR}/src/metadata/attributes.cpp
    ${PROJECT_SOURCE_DIR}/src/metadata/helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/metadata/jmc.cpp
    ${PROJECT_SOURCE_DIR}/src/metadata/modules.cpp
    ${PROJECT_SOURCE_DIR}/src/metadata/sigparse.cpp
    ${PROJECT_SOURCE_DIR}/src/protocol/dap.cpp
    ${PROJECT_SOURCE_DIR}/src/protocol/dap_commands.cpp
    ${PROJECT_SOURCE_DIR}/src/protocol/dap_events.cpp
    ${PROJECT_SOURCE_DIR}/src/protocol/internal_helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/protocol/to_json.cpp
    ${PROJECT_SOURCE_DIR}/src/types/protocol.cpp
    ${PROJECT_SOURCE_DIR}/src/types/types.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/diagnostic_client.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/diagnostic_ipc.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/filesystem.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/ioredirect.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/launch_helpers.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/print.cpp
    ${PROJECT_SOURCE_DIR}/src/utils/utf.cpp
    config/config_test.cpp
    debugger/breakpoints/breakpoint_break_test.cpp
    debugger/breakpoints/breakpoint_entry_test.cpp
    debugger/breakpoints/breakpoint_entry_test_stub.cpp
    debugger/breakpoints/breakpoints_exception_test.cpp
    debugger/breakpoints/breakpoints_exception_test_stub.cpp
    debugger/breakpoints/breakpoints_function_test.cpp
    debugger/breakpoints/breakpoints_function_test_stub.cpp
    debugger/breakpoints/breakpoints_source_test.cpp
    debugger/breakpoints/breakpoints_source_test_stub.cpp
    debugger/breakpoints/breakpoints_test.cpp
    debugger/breakpoints/breakpoints_test_stub.cpp
    debugger/breakpoints/internal_helpers_test.cpp
    debugger/breakpoints/internal_helpers_test_stub.cpp
    debugger/callbacksqueue_test.cpp
    debugger/callbacksqueue_test_stub.cpp
    debugger/evaluation/evalhelpers/debuginfo_test.cpp
    debugger/evaluation/evalhelpers/debuginfo_test_stub.cpp
    debugger/evaluation/evalhelpers/evalexec_test.cpp
    debugger/evaluation/evalhelpers/evalexec_test_stub.cpp
    debugger/evaluation/evalhelpers/evalresolver_test.cpp
    debugger/evaluation/evalhelpers/evalresolver_test_stub.cpp
    debugger/evaluation/evalhelpers/evalwaiter_test.cpp
    debugger/evaluation/evalhelpers/formatspecifier_test.cpp
    debugger/evaluation/evalhelpers/metadata_test.cpp
    debugger/evaluation/evalhelpers/metadata_test_stub.cpp
    debugger/evaluation/evalhelpers/systemtypes_test.cpp
    debugger/evaluation/evalhelpers/textwitheval_test.cpp
    debugger/evaluation/evalhelpers/textwitheval_test_stub.cpp
    debugger/evaluation/evalhelpers/typeproxy_test.cpp
    debugger/evaluation/evalhelpers/typeproxy_test_stub.cpp
    debugger/evaluation/evalhelpers/value_test.cpp
    debugger/evaluation/evalhelpers/value_test_stub.cpp
    debugger/evaluation/evaluation_test.cpp
    debugger/evaluation/evaluation_test_stub.cpp
    debugger/evaluation/primitivetypes/binaryoperators_test.cpp
    debugger/evaluation/primitivetypes/cast_test.cpp
    debugger/evaluation/primitivetypes/types_test.cpp
    debugger/evaluation/primitivetypes/unaryoperators_test.cpp
    debugger/evaluation/stackmachine/handler_elementaccess_test.cpp
    debugger/evaluation/stackmachine/handler_elementaccess_test_stub.cpp
    debugger/evaluation/stackmachine/handler_invocation_test.cpp
    debugger/evaluation/stackmachine/handler_invocation_test_stub.cpp
    debugger/evaluation/stackmachine/handler_literals_test.cpp
    debugger/evaluation/stackmachine/handler_literals_test_stub.cpp
    debugger/evaluation/stackmachine/handler_names_test.cpp
    debugger/evaluation/stackmachine/handler_names_test_stub.cpp
    debugger/evaluation/stackmachine/handler_operators_test.cpp
    debugger/evaluation/stackmachine/handler_operators_test_stub.cpp
    debugger/evaluation/stackmachine/internal_helpers_test.cpp
    debugger/evaluation/stackmachine/internal_helpers_test_stub.cpp
    debugger/evaluation/stackmachine/run_test.cpp
    debugger/evaluation/stackmachine/run_test_stub.cpp
    debugger/evaluation/stackmachine/stackmachine_test.cpp
    debugger/evaluation/stackmachine/stackmachine_test_stub.cpp
    debugger/evaluation/walkers/walker_extensionmethods_test.cpp
    debugger/evaluation/walkers/walker_generatedclassfields_test.cpp
    debugger/evaluation/walkers/walker_generatedclassfields_test_stub.cpp
    debugger/evaluation/walkers/walker_indexers_test.cpp
    debugger/evaluation/walkers/walker_members_test.cpp
    debugger/evaluation/walkers/walker_members_test_stub.cpp
    debugger/evaluation/walkers/walker_methods_test.cpp
    debugger/evaluation/walkers/walker_stackvars_test.cpp
    debugger/evaluation/walkers/walker_stackvars_test_stub.cpp
    debugger/frames_test.cpp
    debugger/frames_test_stub.cpp
    debugger/goto_test.cpp
    debugger/managedcallback_test.cpp
    debugger/managedcallback_test_stub.cpp
    debugger/manageddebugger_test.cpp
    debugger/manageddebugger_test_stub.cpp
    debugger/steppers/stepper_async_test.cpp
    debugger/steppers/stepper_async_test_stub.cpp
    debugger/steppers/stepper_simple_test.cpp
    debugger/steppers/stepper_simple_test_stub.cpp
    debugger/steppers/steppers_test.cpp
    debugger/steppers/steppers_test_stub.cpp
    debugger/threads_test.cpp
    debugger/threads_test_stub.cpp
    debugger/valueprint_test.cpp
    debugger/valueprint_test_stub.cpp
    debugger/variables_test.cpp
    debugger/variables_test_stub.cpp
    debuginfo/asyncinfo_test.cpp
    debuginfo/debuginfo_test.cpp
    debuginfo/debuginfo_test_stub.cpp
    debuginfo/debugsources_test.cpp
    debuginfo/pdbreader_test.cpp
    debuginfo/sourcefilemap_test.cpp
    debuginfo/sourcereference_test.cpp
    expressionparser/helpers_test.cpp
    expressionparser/parser_test.cpp
    gtest_main.cpp
    main_test.cpp
    metadata/attributes_test.cpp
    metadata/corhelpers_test.cpp
    metadata/enumerations_test.cpp
    metadata/helpers_test.cpp
    metadata/jmc_test.cpp
    metadata/metadataname_test.cpp
    metadata/modules_test.cpp
    metadata/sigparse_test.cpp
    protocol/dap_commands_test.cpp
    protocol/dap_events_test.cpp
    protocol/dap_test.cpp
    protocol/debugger_test_stub.cpp
    protocol/internal_helpers_test.cpp
    protocol/to_json_test.cpp
    third-party/base64_test.cpp
    third-party/dnmd_pdb_test.cpp
    third-party/dnmd_test.cpp
    third-party/json_test.cpp
    third-party/miniz_test.cpp
    third-party/tree_sitter_c_sharp_test.cpp
    third-party/tree_sitter_test.cpp
    types/types_test.cpp
    utils/dbgshim_test.cpp
    utils/diagnostic_client_test.cpp
    utils/diagnostic_ipc_test.cpp
    utils/downloader_test.cpp
    utils/dynlibs_test.cpp
    utils/filesystem_test.cpp
    utils/function_ref_test.cpp
    utils/int_to_string_test.cpp
    utils/ioredirect_test.cpp
    utils/launch_helpers_test.cpp
    utils/logger_test.cpp
    utils/memorybuffer_test.cpp
    utils/platform_test.cpp
    utils/print_test.cpp
    utils/remote_console_test.cpp
    utils/remote_server_test.cpp
    utils/torelease_test.cpp
    utils/utf_test.cpp
    utils/utftoupper_test.cpp
)

# src/buildinfo.cpp is compiled with the same build information definitions as the dncdbg target.
set_source_files_properties(${PROJECT_SOURCE_DIR}/src/buildinfo.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "BUILD_TYPE=${CMAKE_BUILD_TYPE};OS_NAME=${CMAKE_SYSTEM_NAME};CPU_ARCH=${CLR_CMAKE_TARGET_ARCH}"
)

# The tests compile src/main.cpp to cover its command-line handling, but main() itself is excluded:
# the test executable has its own entry point (gtest_main.cpp).
set_source_files_properties(${PROJECT_SOURCE_DIR}/src/main.cpp PROPERTIES COMPILE_DEFINITIONS "DNCDBG_NO_MAIN")

# The PDB reader doubles in debuginfo_test_stub.cpp and the real PDB reader define the same functions, so the real
# PDB reader and its tests are compiled under a different namespace, which lets both be linked into the test
# executable.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debuginfo/pdbreader.cpp
    debuginfo/pdbreader_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "PDBReader=PDBReaderTest"
)

# The source reference tests run the source reference layer against the real PDB reader, which is compiled under the
# PDBReaderTest namespace (see above). The layer and its tests are compiled under the SourceReferenceTest namespace,
# so the tests exercise the real layer instead of the source reference doubles of debuginfo_test_stub.cpp.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debuginfo/sourcereference.cpp
    PROPERTIES COMPILE_DEFINITIONS "SourceReference=SourceReferenceTest;PDBReader=PDBReaderTest"
)
set_source_files_properties(
    debuginfo/sourcereference_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "SourceReference=SourceReferenceTest"
)

# The callbacks queue tests double GetFirstStackFrameWithSource() in debugger/callbacksqueue_test_stub.cpp and the
# eval resolver tests double GetFrameAt() in debugger/evaluation/evalhelpers/evalresolver_test_stub.cpp, so the frames
# layer and its tests are compiled with these functions renamed, which lets the real functions and their doubles be
# linked into the test executable.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/frames.cpp
    debugger/frames_test.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "GetFirstStackFrameWithSource=GetFirstStackFrameWithSourceTest;GetFrameAt=GetFrameAtTest"
)

# The DAP protocol tests double the ManagedDebugger namespace in protocol/debugger_test_stub.cpp, so the managed
# debugger and its tests are compiled under the ManagedDebuggerTest namespace, which lets the real debugger and its
# double be linked into the test executable.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/manageddebugger.cpp
    debugger/manageddebugger_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "ManagedDebugger=ManagedDebuggerTest"
)

# The callbacks queue, managed callback and managed debugger tests double the Threads namespace, and the frames tests
# double the EvalValueHelpers namespace. The threads layer and the doubles of its tests are therefore compiled with
# both namespaces renamed, which lets the real threads layer and the doubles of the layers that resolve the thread
# name be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/threads.cpp
    debugger/threads_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS "Threads=ThreadsTest;EvalValueHelpers=EvalValueHelpersTest"
)
set_source_files_properties(
    debugger/threads_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Threads=ThreadsTest"
)

# The threads tests double PrintStringValue() and the variables tests double PrintValue(), so the value printer is
# compiled with both functions renamed to PrintStringValueTest and PrintValueTest, which lets the real value printer
# and the doubles of those functions be linked into the test executable together. The frames tests double the
# evaluation helpers, so the value printer and the doubles of the layers that it calls are compiled with those names
# renamed as well.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/valueprint.cpp
    debugger/valueprint_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "PrintValue=PrintValueTest;PrintStringValue=PrintStringValueTest;EvalValueHelpers=EvalValueHelpersValuePrintTest;EvalExec=EvalExecValuePrintTest;EvalTextHelpers=EvalTextHelpersValuePrintTest"
)
set_source_files_properties(
    debugger/valueprint_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "PrintValue=PrintValueTest;PrintStringValue=PrintStringValueTest"
)

# The async stepper tests double the async info layer, the simple stepper, the evaluation layer, the evaluation
# helpers, the evaluation metadata helpers and the threads layer. The test executable links the real async info layer
# and the doubles of the other test suites, so the async stepper and the doubles of its tests are compiled with those
# names renamed, which lets the real async stepper and the doubles of its tests be linked into the test executable
# together with them.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/stepper_async.cpp
    debugger/steppers/stepper_async_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "AsyncInfo=AsyncInfoAsyncStepperTest;EvalExec=EvalExecAsyncStepperTest;EvalMetadataHelpers=EvalMetadataHelpersAsyncStepperTest;EvalValueHelpers=EvalValueHelpersAsyncStepperTest;SimpleStepper=SimpleStepperAsyncStepperTest;Threads=ThreadsAsyncStepperTest"
)

# The simple stepper tests double the debug info layer and the threads layer. The test executable links the real debug
# info layer and the doubles of the other test suites, so the simple stepper and the doubles of its tests are compiled
# with those names renamed, which lets the real simple stepper and the doubles of its tests be linked into the test
# executable together with them.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/stepper_simple.cpp
    debugger/steppers/stepper_simple_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS "DebugInfo=DebugInfoSimpleStepperTest;Threads=ThreadsSimpleStepperTest"
)

# The steppers facade tests double the simple stepper, the async stepper and the debug info layer, which the other
# test suites double as well. The steppers facade and the doubles of its tests are therefore compiled with those
# names renamed, which lets the real steppers facade and the doubles of the layers that it calls be linked into the
# test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/steppers/steppers.cpp
    debugger/steppers/steppers_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "AsyncStepper=AsyncStepperSteppersTest;DebugInfo=DebugInfoSteppersTest;SimpleStepper=SimpleStepperSteppersTest;Steppers=SteppersTest"
)
set_source_files_properties(
    debugger/steppers/steppers_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Steppers=SteppersTest"
)

# The managed debugger tests double the Variables namespace, so the variables layer and its tests are compiled under
# the VariablesTest namespace, which lets the real variables layer and its tests be linked into the test executable
# together with the double of the managed debugger tests. The threads, frames and value printer tests double the
# walkers, the format specifier parser, the expression evaluation, the evaluation helpers and the display text
# builder, which are the layers that the variables layer calls, so the variables layer and the doubles of its tests
# are compiled with those names renamed as well. The value printer is not renamed for the variables tests: the double
# of variables_test_stub.cpp provides PrintValue() for the variables layer, since the real value printer is compiled
# with PrintValue() renamed (see above).
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/variables.cpp
    debugger/variables_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "Variables=VariablesTest;Walkers=WalkersVariablesTest;EvalStackMachine=EvalStackMachineVariablesTest;EvalFormatSpecifiers=EvalFormatSpecifiersVariablesTest;EvalExec=EvalExecVariablesTest;EvalValueHelpers=EvalValueHelpersVariablesTest;EvalTextHelpers=EvalTextHelpersVariablesTest"
)
set_source_files_properties(
    debugger/variables_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Variables=VariablesTest"
)

# The exception breakpoints tests double the walkers, the evaluation helpers, the metadata helpers and the value
# printer, which the other test suites double as well. The exception breakpoints layer and the doubles of its tests are
# therefore compiled with those names renamed, which lets the real exception breakpoints layer and the doubles of the
# layers that it calls be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_exception.cpp
    debugger/breakpoints/breakpoints_exception_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "Walkers=WalkersExceptionTest;EvalValueHelpers=EvalValueHelpersExceptionTest;EvalMetadataHelpers=EvalMetadataHelpersExceptionTest;MetadataHelpers=MetadataHelpersExceptionTest;PrintValue=PrintValueExceptionTest"
)

# The function breakpoints tests double the breakpoint helpers, the debug info layer and the metadata helpers, which
# the other test suites double as well. The function breakpoints layer and the doubles of its tests are therefore
# compiled with those names renamed, which lets the real function breakpoints layer and the doubles of the layers
# that it calls be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_function.cpp
    debugger/breakpoints/breakpoints_function_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "BreakpointHelpers=BreakpointHelpersFunctionTest;DebugInfo=DebugInfoFunctionTest;MetadataHelpers=MetadataHelpersFunctionTest"
)

# The source breakpoints tests double the breakpoint helpers, the debug info layer, the metadata helpers, the source
# reference layer, the evaluation helpers, the threads layer and the frames layer, which the other test suites double
# as well. The source breakpoints layer and the doubles of its tests are therefore compiled with those names renamed,
# which lets the real source breakpoints layer and the doubles of the layers that it calls be linked into the test
# executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints_source.cpp
    debugger/breakpoints/breakpoints_source_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "BreakpointHelpers=BreakpointHelpersSourceTest;DebugInfo=DebugInfoSourceTest;EvalMetadataHelpers=EvalMetadataHelpersSourceTest;EvalTextHelpers=EvalTextHelpersSourceTest;GetStackFrames=GetStackFramesSourceTest;MetadataHelpers=MetadataHelpersSourceTest;SourceReference=SourceReferenceSourceTest;Threads=ThreadsSourceTest"
)

# The breakpoints facade tests double the breakpoint layers and the breakpoint helpers, which the other test suites
# double as well. The breakpoints facade and the doubles of its tests are therefore compiled with those names renamed,
# which lets the real breakpoints facade and the doubles of the layers that it calls be linked into the test executable
# together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/breakpoints.cpp
    debugger/breakpoints/breakpoints_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "BreakBreakpoint=BreakBreakpointTest;BreakpointHelpers=BreakpointHelpersTest;Breakpoints=BreakpointsTest;EntryBreakpoint=EntryBreakpointTest;ExceptionBreakpoints=ExceptionBreakpointsTest;FunctionBreakpoints=FunctionBreakpointsTest;SourceBreakpoints=SourceBreakpointsTest"
)
set_source_files_properties(
    debugger/breakpoints/breakpoints_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Breakpoints=BreakpointsTest"
)

# The breakpoint helpers tests double the expression evaluation, the metadata helpers and the value printer, which
# the other test suites double as well. The breakpoint helpers layer and the doubles of its tests are therefore
# compiled with those names renamed, which lets the real breakpoint helpers layer and the doubles of the layers that
# it calls be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/breakpoints/internal_helpers.cpp
    debugger/breakpoints/internal_helpers_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "BreakpointHelpers=BreakpointHelpersInternalTest;EvalStackMachine=EvalStackMachineInternalTest;MetadataHelpers=MetadataHelpersInternalTest;PrintValue=PrintValueInternalTest"
)
set_source_files_properties(
    debugger/breakpoints/internal_helpers_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "BreakpointHelpers=BreakpointHelpersInternalTest"
)

# The evaluation tests double the eval exec helpers, the system types layer, the eval waiter, the type proxy helpers and
# the walkers, which the other test suites double as well. The evaluation layer and the doubles of its tests are
# therefore compiled with those names renamed, which lets the real evaluation layer and the doubles of its tests be
# linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evaluation.cpp
    debugger/evaluation/evaluation_test.cpp
    debugger/evaluation/evaluation_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecEvaluationTest;EvalWaiter=EvalWaiterEvaluationTest;Evaluation=EvaluationTest;SystemTypes=SystemTypesEvaluationTest;TypeProxy=TypeProxyEvaluationTest;Walkers=WalkersEvaluationTest"
)

# The eval debug info helpers tests double the debug info layer, the metadata helpers and the signature parser, which
# the other test suites double as well. The eval resolver tests double GetFrameAt(), which the eval debug info helpers
# layer calls as well. The eval debug info helpers layer and the doubles of its tests are therefore compiled with
# those names renamed, which lets the real eval debug info helpers layer and the doubles of the layers that it calls
# be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/debuginfo.cpp
    debugger/evaluation/evalhelpers/debuginfo_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "DebugInfo=DebugInfoEvalDebugInfoHelpersTest;GetFrameAt=GetFrameAtTest;MetadataHelpers=MetadataHelpersEvalDebugInfoHelpersTest;ParseElementType=ParseElementTypeEvalDebugInfoHelpersTest"
)

# The eval exec helpers tests double the eval waiter, the evaluation metadata helpers, the evaluation value helpers,
# the metadata helpers, the modules layer, the walkers, the system types layer, the primitive types layer and the
# value printer, which the other test suites double as well. The eval exec helpers layer and the doubles of its tests
# are therefore compiled with those names renamed, which lets the real eval exec helpers layer and the doubles of the
# layers that it calls be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalexec.cpp
    debugger/evaluation/evalhelpers/evalexec_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalMetadataHelpers=EvalMetadataHelpersEvalExecTest;EvalValueHelpers=EvalValueHelpersEvalExecTest;EvalWaiter=EvalWaiterEvalExecTest;MetadataHelpers=MetadataHelpersEvalExecTest;Modules=ModulesEvalExecTest;PrimitiveTypes=PrimitiveTypesEvalExecTest;PrintStringValue=PrintStringValueEvalExecTest;SystemTypes=SystemTypesEvalExecTest;Walkers=WalkersEvalExecTest"
)

# The eval resolver tests double the eval debug info helpers, the evaluation metadata helpers, the metadata helpers
# and the walkers, which the other test suites double as well. The eval resolver layer and the doubles of its tests
# are therefore compiled with those names renamed, which lets the real eval resolver layer and the doubles of the
# layers that it calls be linked into the test executable together with the doubles of the other test suites. The
# frames layer is compiled with GetFrameAt() renamed (see above) and the eval resolver doubles it, so the eval
# resolver calls the GetFrameAt() of its own tests. The resolver declares the setter data of the walkers in its own
# interface, so the eval resolver tests are compiled with the walkers renamed as well.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalresolver.cpp
    debugger/evaluation/evalhelpers/evalresolver_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalDebugInfoHelpers=EvalDebugInfoHelpersEvalResolverTest;EvalMetadataHelpers=EvalMetadataHelpersEvalResolverTest;MetadataHelpers=MetadataHelpersEvalResolverTest;Walkers=WalkersEvalResolverTest"
)
set_source_files_properties(
    debugger/evaluation/evalhelpers/evalresolver_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Walkers=WalkersEvalResolverTest"
)

# The other test suites double the eval waiter, so the eval waiter and its tests are compiled under the
# EvalWaiterTest namespace, which lets the real eval waiter and the doubles of the other test suites be linked into
# the test executable together. The eval waiter tests serve the managed debugging API with the doubles of
# evalwaiter_test_util.h, so they need no stub of their own.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/evalwaiter.cpp
    debugger/evaluation/evalhelpers/evalwaiter_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalWaiter=EvalWaiterTest"
)

# The eval metadata helpers tests double the frames layer, the modules layer, the walkers, the evaluation value
# helpers and the debug info layer, which the other test suites double as well. The eval metadata helpers layer and
# the doubles of its tests are therefore compiled with those names renamed, which lets the real eval metadata helpers
# layer and the doubles of the layers that it calls be linked into the test executable together with the doubles of
# the other test suites. The eval metadata helpers are compiled under the EvalMetadataHelpersTest namespace, so the
# other test suites, whose stubs double the eval metadata helpers, keep their own doubles.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/metadata.cpp
    debugger/evaluation/evalhelpers/metadata_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "DebugInfo=DebugInfoEvalMetadataHelpersTest;EvalMetadataHelpers=EvalMetadataHelpersTest;EvalValueHelpers=EvalValueHelpersEvalMetadataHelpersTest;GetFrameAt=GetFrameAtEvalMetadataHelpersTest;Modules=ModulesEvalMetadataHelpersTest;Walkers=WalkersEvalMetadataHelpersTest"
)
set_source_files_properties(
    debugger/evaluation/evalhelpers/metadata_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalMetadataHelpers=EvalMetadataHelpersTest"
)

# The managed callback tests and the eval exec helpers tests double the system types layer in
# debugger/managedcallback_test_stub.cpp and debugger/evaluation/evalhelpers/evalexec_test_stub.cpp, so the system
# types layer and its tests are compiled under the SystemTypesTest namespace, which lets the real system types layer
# and the doubles of the other test suites be linked into the test executable together. The system types tests serve
# the managed debugging API with the doubles of systemtypes_test_util.h, so they need no stub of their own.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/systemtypes.cpp
    debugger/evaluation/evalhelpers/systemtypes_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "SystemTypes=SystemTypesTest"
)

# The text with eval tests double the stack machine and the value printer, which the other test suites double as
# well. The text with eval helpers and the doubles of its tests are therefore compiled with those names renamed,
# which lets the real text with eval helpers and the doubles of its tests be linked into the test executable together
# with the doubles of the other test suites. PrintValue() is renamed as well, since the variables tests link their own
# PrintValue() double without a rename (see above).
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/textwitheval.cpp
    debugger/evaluation/evalhelpers/textwitheval_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalStackMachine=EvalStackMachineTextWithEvalTest;PrintValue=PrintValueTextWithEvalTest"
)

# The type proxy tests double the expression evaluation and the modules layer, which the other test suites double as
# well, and the managed callback tests double the type proxy helpers. The type proxy helpers and the doubles of its
# tests are therefore compiled with those names renamed, which lets the real type proxy helpers and the doubles of
# their tests be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/typeproxy.cpp
    debugger/evaluation/evalhelpers/typeproxy_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecTypeProxyTest;Modules=ModulesTypeProxyTest;TypeProxy=TypeProxyTest"
)
set_source_files_properties(
    debugger/evaluation/evalhelpers/typeproxy_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "TypeProxy=TypeProxyTest"
)

# The evaluation value helpers tests double the system types layer and the walkers, which the other test suites double
# as well, and the other test suites double the evaluation value helpers. The evaluation value helpers and the doubles
# of their tests are therefore compiled with those names renamed, which lets the real evaluation value helpers and the
# doubles of their tests be linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/evalhelpers/value.cpp
    debugger/evaluation/evalhelpers/value_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalValueHelpers=EvalValueHelpersValueTest;SystemTypes=SystemTypesValueTest;Walkers=WalkersValueTest"
)
set_source_files_properties(
    debugger/evaluation/evalhelpers/value_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalValueHelpers=EvalValueHelpersValueTest;SystemTypes=SystemTypesValueTest"
)

# The cast tests double no project layer: the cast layer follows the references and unboxes the values through the
# evaluation value helpers, which the other test suites double. The cast layer is therefore compiled with the
# evaluation value helpers renamed the same way as in the evaluation value helper tests (see above), which lets it run
# against the real evaluation value helpers of those tests. The primitive types layer that the cast layer calls is
# compiled into the test executable without a rename.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/primitivetypes/cast.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalValueHelpers=EvalValueHelpersValueTest"
)

# The element access handler tests double the evaluation exec helpers, the evaluation value helpers and the primitive
# types layer, which the other test suites double as well. The element access handler and the doubles of its tests are
# therefore compiled with those names renamed, which lets the real element access handler and the doubles of the
# layers that it calls be linked into the test executable together with the doubles of the other test suites. The
# walkers are not renamed: only these tests double WalkIndexers(), and the stack entries that the handler and the tests
# share hold the setter data of the walkers, so the setter data type must stay the same in every translation unit of
# these tests.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_elementaccess.cpp
    debugger/evaluation/stackmachine/handler_elementaccess_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecElementAccessTest;EvalValueHelpers=EvalValueHelpersElementAccessTest;PrimitiveTypes=PrimitiveTypesElementAccessTest"
)

# The method invocation and object creation handler tests double the stack machine helpers, the evaluation debug info
# helpers, the evaluation metadata helpers, the eval resolver, the evaluation exec helpers, the system types layer
# and the evaluation value helpers, which the other test suites double as well. The invocation handler and the doubles
# of its tests are therefore compiled with the names of those layers renamed, which lets the real handler and the
# doubles of its tests be linked into the test executable together with the doubles of the other test suites. The
# stack machine namespace is renamed as well, since the handler and its tests exchange the stack entries and the
# evaluation data of that namespace, and the element access handler tests link their own stack machine helpers without
# a rename. The tests double the walkers too, but the walkers are not renamed: the stack entries that the handler and
# the tests share hold the setter data of the walkers, so the setter data type must stay the same in every translation
# unit of these tests. The metadata helpers (MetadataHelpers) are not renamed either: the name helpers that the
# handler calls are the real ones.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_invocation.cpp
    debugger/evaluation/stackmachine/handler_invocation_test.cpp
    debugger/evaluation/stackmachine/handler_invocation_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalDebugInfoHelpers=EvalDebugInfoHelpersInvocationTest;EvalExec=EvalExecInvocationTest;EvalMetadataHelpers=EvalMetadataHelpersInvocationTest;EvalResolver=EvalResolverInvocationTest;EvalStackMachine=EvalStackMachineInvocationTest;EvalValueHelpers=EvalValueHelpersInvocationTest;SystemTypes=SystemTypesInvocationTest"
)

# The literal handler tests double the evaluation exec helpers, the primitive types layer and the system types layer,
# which the other test suites double as well. The literal handlers and the doubles of their tests are therefore
# compiled with those names renamed, which lets the real handlers and the doubles of their tests be linked into the
# test executable together with the doubles of the other test suites. The stack machine namespace is renamed as well,
# since the handlers and their tests exchange the stack entries and the evaluation data of that namespace, and the
# other stack machine test suites provide their own stack machine helpers. The stack machine helpers that the handlers
# call are the real ones: the double of the internal name replacement calls the real helper, which internal_helpers.cpp
# provides under the namespace of the stack machine helper tests (see below). The walkers are not renamed: the stack
# entries that the handlers and the tests share hold the setter data of the walkers, so the setter data type must stay
# the same in every translation unit of these tests.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_literals.cpp
    debugger/evaluation/stackmachine/handler_literals_test.cpp
    debugger/evaluation/stackmachine/handler_literals_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecLiteralsTest;EvalStackMachine=EvalStackMachineLiteralsTest;PrimitiveTypes=PrimitiveTypesLiteralsTest;SystemTypes=SystemTypesLiteralsTest"
)

# The name handler tests double the stack machine helpers, which the other stack machine test suites double as well.
# The name handlers and the doubles of their tests are therefore compiled with the stack machine namespace renamed,
# which lets the real handlers and the doubles of their tests be linked into the test executable together with the
# doubles of the other test suites. The internal name replacement is doubled as well, since the real helper of
# internal_helpers.cpp is compiled under the namespace of the stack machine helper tests; the literal handler tests
# cover the real restoration. The display type names of the metadata helpers are the real ones. The walkers are not
# renamed: the stack entries that the handlers and the tests share hold the setter data of the walkers, so the setter
# data type must stay the same in every translation unit of these tests.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_names.cpp
    debugger/evaluation/stackmachine/handler_names_test.cpp
    debugger/evaluation/stackmachine/handler_names_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalStackMachine=EvalStackMachineNamesTest"
)

# The operator handler tests double the stack machine helpers, the evaluation exec helpers, the evaluation value
# helpers, the primitive types layer, the walkers and the value printer, which the other test suites double as well.
# The operator handlers and the doubles of their tests are therefore compiled with those names renamed, which lets the
# real handlers and the doubles of their tests be linked into the test executable together with the doubles of the
# other test suites. The walkers are renamed as well, since the handlers walk the methods of the operands and the
# other test suites double the same walk: the stack entries that the handlers and the tests share hold the setter data
# of the walkers, so the handlers and all their test files are compiled with the same renamed walkers namespace. The
# metadata helpers (MetadataHelpers) are not renamed: the display and the metadata type names that the handlers
# resolve are the real ones.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/handler_operators.cpp
    debugger/evaluation/stackmachine/handler_operators_test.cpp
    debugger/evaluation/stackmachine/handler_operators_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecOperatorsTest;EvalStackMachine=EvalStackMachineOperatorsTest;EvalValueHelpers=EvalValueHelpersOperatorsTest;PrimitiveTypes=PrimitiveTypesOperatorsTest;PrintStringValue=PrintStringValueOperatorsTest;Walkers=WalkersOperatorsTest"
)

# The stack machine helper tests double the eval resolver, the evaluation debug info helpers, the evaluation exec
# helpers, the evaluation value helpers and the walkers, which the other test suites double as well. The stack machine
# helpers and the doubles of their tests are therefore compiled with those names renamed, which lets the real helpers
# and the doubles of their tests be linked into the test executable together with the doubles of the other test
# suites. The metadata helpers (MetadataHelpers) are not renamed: the metadata names of the types are the real ones.
# The literal handler tests restore the internal names of a string literal with the real helper of this test suite.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/internal_helpers.cpp
    debugger/evaluation/stackmachine/internal_helpers_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalDebugInfoHelpers=EvalDebugInfoHelpersInternalHelpersTest;EvalExec=EvalExecInternalHelpersTest;EvalResolver=EvalResolverInternalHelpersTest;EvalStackMachine=EvalStackMachineInternalHelpersTest;EvalValueHelpers=EvalValueHelpersInternalHelpersTest;Walkers=WalkersInternalHelpersTest"
)
set_source_files_properties(
    debugger/evaluation/stackmachine/internal_helpers_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalStackMachine=EvalStackMachineInternalHelpersTest;Walkers=WalkersInternalHelpersTest"
)

# The stack machine run tests double the expression parser and the handlers of the stack machine. The other test suites
# link the real expression parser and the real handlers, so the run and the doubles of its tests are therefore compiled
# with the expression parser and the stack machine renamed, which lets the real run and the doubles of its tests be
# linked into the test executable together with the real expression parser and the real handlers of the other test
# suites. The internal name replacement is the real one: the double of the internal name replacement calls the real
# helper, which internal_helpers.cpp provides under the namespace of the stack machine helper tests.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/run.cpp
    debugger/evaluation/stackmachine/run_test.cpp
    debugger/evaluation/stackmachine/run_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS "EvalStackMachine=EvalStackMachineRunTest;Parser=ParserRunTest"
)

# The stack machine tests double the stack machine run, the stack machine helpers and the primitive types layer, which
# the other test suites double as well. The stack machine and the doubles of its tests are therefore compiled with those
# names renamed, which lets the real stack machine and the doubles of its tests be linked into the test executable
# together with the doubles of the other test suites. The metadata helpers (MetadataHelpers) are not renamed: the
# metadata type names that the stack machine compares are the real ones.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/stackmachine/stackmachine.cpp
    debugger/evaluation/stackmachine/stackmachine_test.cpp
    debugger/evaluation/stackmachine/stackmachine_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalStackMachine=EvalStackMachineStackMachineTest;PrimitiveTypes=PrimitiveTypesStackMachineTest"
)

# The other test suites double the walkers, so the extension method walker and its tests are compiled under the
# WalkersExtensionMethodsTest namespace, which lets the real walker and the doubles of the other test suites be linked
# into the test executable together.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_extensionmethods.cpp
    debugger/evaluation/walkers/walker_extensionmethods_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Walkers=WalkersExtensionMethodsTest"
)

# The generated class fields walker tests call the real walker and double the evaluation value helpers and the debug
# info layer, which the other test suites double as well. The generated class fields walker and the doubles of its
# tests are therefore compiled with those names renamed, which lets the real walker and the doubles of its tests be
# linked into the test executable together with the doubles of the other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_generatedclassfields.cpp
    debugger/evaluation/walkers/walker_generatedclassfields_test.cpp
    debugger/evaluation/walkers/walker_generatedclassfields_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "DebugInfo=DebugInfoGeneratedClassFieldsTest;EvalValueHelpers=EvalValueHelpersGeneratedClassFieldsTest;Walkers=WalkersGeneratedClassFieldsTest"
)

# The other test suites double the walkers, so the indexer walker and its tests are compiled under the
# WalkersIndexersTest namespace, which lets the real walker and the doubles of the other test suites be linked into
# the test executable together.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_indexers.cpp
    debugger/evaluation/walkers/walker_indexers_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Walkers=WalkersIndexersTest"
)

# The member walker tests double the walkers, the evaluation helpers, the frames layer, the primitive types layer, the
# system types layer and the type proxy helpers, which the other test suites double as well. The member walker and
# the doubles of its tests are therefore compiled with those names renamed, which lets the real member walker and the
# doubles of its tests be linked into the test executable together with the doubles of the other test suites. The
# metadata helpers (MetadataHelpers) are not renamed: the metadata type names that the member walkers resolve are the
# real ones.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_members.cpp
    debugger/evaluation/walkers/walker_members_test.cpp
    debugger/evaluation/walkers/walker_members_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "EvalExec=EvalExecMembersTest;EvalValueHelpers=EvalValueHelpersMembersTest;GetFrameAt=GetFrameAtMembersTest;PrimitiveTypes=PrimitiveTypesMembersTest;SystemTypes=SystemTypesMembersTest;TypeProxy=TypeProxyMembersTest;Walkers=WalkersMembersTest"
)

# The other test suites double the walkers, so the method walker and its tests are compiled under the
# WalkersMethodsTest namespace, which lets the real walker and the doubles of the other test suites be linked into
# the test executable together.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_methods.cpp
    debugger/evaluation/walkers/walker_methods_test.cpp
    PROPERTIES COMPILE_DEFINITIONS "Walkers=WalkersMethodsTest"
)

# The stack variables walker tests double the walkers, the frames layer, the evaluation value helpers, the evaluation
# metadata helpers, the evaluation exec helpers and the debug info layer, which the other test suites double as well.
# The stack variables walker and the doubles of its tests are therefore compiled with those names renamed, which lets
# the real walker and the doubles of its tests be linked into the test executable together with the doubles of the
# other test suites.
set_source_files_properties(
    ${PROJECT_SOURCE_DIR}/src/debugger/evaluation/walkers/walker_stackvars.cpp
    debugger/evaluation/walkers/walker_stackvars_test.cpp
    debugger/evaluation/walkers/walker_stackvars_test_stub.cpp
    PROPERTIES COMPILE_DEFINITIONS
    "DebugInfo=DebugInfoStackVarsTest;EvalExec=EvalExecStackVarsTest;EvalMetadataHelpers=EvalMetadataHelpersStackVarsTest;EvalValueHelpers=EvalValueHelpersStackVarsTest;GetFrameAt=GetFrameAtStackVarsTest;Walkers=WalkersStackVarsTest"
)

add_executable(dncdbg_unit_tests ${DNCDBG_UNIT_TEST_SOURCES})

target_include_directories(dncdbg_unit_tests PRIVATE
    # The project root lets the tests include the test helper headers as "unit-tests/...", mirroring
    # how the sources under src/ include their own headers relative to src/.
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third-party
    # buildinfo_vcs.h is generated in the src build directory for src/buildinfo.cpp.
    ${PROJECT_BINARY_DIR}/src/generated
)

# src/main.cpp uses the filename collision build option in PrintBuildinfo(), so the tests must see
# the same definition as the dncdbg target (see src/CMakeLists.txt).
if(CASE_SENSITIVE_FILENAME_COLLISION)
    target_compile_definitions(dncdbg_unit_tests PRIVATE CASE_SENSITIVE_FILENAME_COLLISION)
else()
    target_compile_definitions(dncdbg_unit_tests PRIVATE CASE_INSENSITIVE_FILENAME_COLLISION)
endif()

target_link_libraries(dncdbg_unit_tests PRIVATE
    # The managed debugging API test doubles compare the requested interface ID with the IID constants, which
    # corguids provides (same library as the dncdbg target in src/CMakeLists.txt).
    corguids
    dnmd_pdb
    miniz
    tree-sitter-csharp
)

# The dbgshim tests load the real library built by third-party/diagnostics/src/dbgshim. The test executable
# is not placed next to that library, so its full path is passed to the tests.
add_dependencies(dncdbg_unit_tests dbgshim)
# buildinfo_vcs.h is regenerated on every build, so buildinfo.cpp (compiled into the tests) stays current.
add_dependencies(dncdbg_unit_tests buildinfo)
target_compile_definitions(dncdbg_unit_tests PRIVATE DNCDBG_DBGSHIM_PATH="$<TARGET_FILE:dbgshim>")

# The test executable provides its own main() (gtest_main.cpp) instead of googletest's gtest_main:
# main() starts the watchdog that limits every test execution to 10 seconds. On 32-bit Windows it is
# also declared explicitly as __cdecl, see the comment in gtest_main.cpp.
target_link_libraries(dncdbg_unit_tests PRIVATE GTest::gtest)

if(WIN32)
    # utils/dbgshim.h includes <palclr.h> and <cor.h>, and utils/utf.h uses the PAL types.
    # Same diagnostics include directories as the dncdbg target in src/CMakeLists.txt.
    target_include_directories(dncdbg_unit_tests SYSTEM PRIVATE
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/prebuilt/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/debug/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/native
        ${PROJECT_SOURCE_DIR}/third-party/dnmd/src/inc
    )

    # Windows is built with MSVC only (clang is not supported on Windows).
    target_sources(dncdbg_unit_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/utils/diagnostic_ipc_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/downloader_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/dynlibs_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/filesystem_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/ioredirect_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/memorybuffer_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/platform_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_win32.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/winexit.cpp
        utils/diagnostic_client_win32_test.cpp
        utils/diagnostic_ipc_win32_test.cpp
        utils/downloader_win32_test.cpp
        utils/dynlibs_win32_test.cpp
        utils/filesystem_win32_test.cpp
        utils/ioredirect_win32_test.cpp
        utils/logger_win32_test.cpp
        utils/memorybuffer_win32_test.cpp
        utils/platform_win32_test.cpp
        utils/remote_console_win32_test.cpp
        utils/remote_server_win32_test.cpp
        utils/winexit_test.cpp
    )

    # remote_server_win32.cpp uses Winsock (same library as the dncdbg target in src/CMakeLists.txt).
    # downloader_win32.cpp uses WinHTTP, the same library as the dncdbg target in src/CMakeLists.txt.
    target_link_libraries(dncdbg_unit_tests PRIVATE ws2_32 winhttp)

    # Fix issue with std::numeric_limits<T>::max() and std::max()
    target_compile_definitions(dncdbg_unit_tests PRIVATE NOMINMAX)

    # The test sources contain non-ASCII string literals. Compile them as UTF-8
    # (src/CMakeLists.txt sets this only for its own targets).
    target_compile_options(dncdbg_unit_tests PRIVATE /execution-charset:utf-8)
elseif(APPLE)
    # utils/utf.h includes <pal_mstypes.h> (FEATURE_PAL). Same PAL include directories as src/CMakeLists.txt.
    target_include_directories(dncdbg_unit_tests SYSTEM PRIVATE
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc/rt
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/prebuilt/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/debug/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/native
    )

    # utils/utf.cpp uses iconv. Same linkage as the dncdbg target in src/CMakeLists.txt.
    find_package(Iconv REQUIRED)
    # See src/CMakeLists.txt: the SDK include directory from Iconv::Iconv breaks libc++ headers.
    set_target_properties(Iconv::Iconv PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "")
    target_link_libraries(dncdbg_unit_tests PRIVATE Iconv::Iconv)

    target_sources(dncdbg_unit_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/utils/diagnostic_ipc_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/downloader_macos.mm
        ${PROJECT_SOURCE_DIR}/src/utils/dynlibs_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/filesystem_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/ioredirect_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/kqueue.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/memorybuffer_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/platform_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_macos.mm
        utils/diagnostic_client_unix_test.cpp
        utils/diagnostic_ipc_unix_test.cpp
        utils/downloader_macos_test.cpp
        utils/dynlibs_unix_test.cpp
        utils/filesystem_unix_test.cpp
        utils/ioredirect_unix_test.cpp
        utils/kqueue_test.cpp
        utils/logger_unix_test.cpp
        utils/memorybuffer_unix_test.cpp
        utils/platform_unix_test.cpp
        utils/remote_console_unix_test.cpp
        utils/remote_server_unix_test.cpp
    )

    find_library(CORE_FOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    # downloader_macos.mm uses NSURLSession, the same framework as the dncdbg target in src/CMakeLists.txt.
    find_library(FOUNDATION_FRAMEWORK Foundation REQUIRED)
    target_link_libraries(dncdbg_unit_tests PRIVATE
        ${CORE_FOUNDATION_FRAMEWORK}
        ${FOUNDATION_FRAMEWORK}
    )
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # utils/utf.h includes <pal_mstypes.h> (FEATURE_PAL). Same PAL include directories as src/CMakeLists.txt.
    target_include_directories(dncdbg_unit_tests SYSTEM PRIVATE
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/inc/rt
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/pal/prebuilt/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/debug/inc
        ${PROJECT_SOURCE_DIR}/third-party/diagnostics/src/shared/native
    )

    # utils/utf.cpp uses iconv. Same linkage as the dncdbg target in src/CMakeLists.txt.
    find_package(Iconv REQUIRED)
    target_link_libraries(dncdbg_unit_tests PRIVATE Iconv::Iconv)

    # downloader_unix.cpp needs the libcurl headers only; the library is loaded at run time.
    # Same header lookup as the dncdbg target in src/CMakeLists.txt.
    find_path(CURL_INCLUDE_DIR curl/curl.h)
    if(NOT CURL_INCLUDE_DIR)
        message(FATAL_ERROR "curl/curl.h not found: install the libcurl development package (e.g. libcurl4-openssl-dev)")
    endif()
    target_include_directories(dncdbg_unit_tests SYSTEM PRIVATE ${CURL_INCLUDE_DIR})

    target_sources(dncdbg_unit_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/utils/diagnostic_ipc_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/downloader_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/dynlibs_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/filesystem_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/ioredirect_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/memorybuffer_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/platform_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_console.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/remote_server.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/utftoupper_unix.cpp
        ${PROJECT_SOURCE_DIR}/src/utils/waitpid.cpp
        utils/diagnostic_client_unix_test.cpp
        utils/diagnostic_ipc_unix_test.cpp
        utils/downloader_linux_test.cpp
        utils/dynlibs_unix_test.cpp
        utils/filesystem_unix_test.cpp
        utils/ioredirect_unix_test.cpp
        utils/logger_unix_test.cpp
        utils/memorybuffer_unix_test.cpp
        utils/platform_unix_test.cpp
        utils/remote_console_unix_test.cpp
        utils/remote_server_unix_test.cpp
        utils/waitpid_test.cpp
    )

    # Same libraries as the dncdbg target: waitpid.cpp uses dlsym() and std::thread.
    target_link_libraries(dncdbg_unit_tests PRIVATE
        dl
        pthread
    )
endif()

add_test(NAME dncdbg_unit_tests COMMAND dncdbg_unit_tests)
