### Setup ###
# Don't run tests on CI when we're building specific bindings...
if(OSSIA_CI)
  if(OSSIA_PD_ONLY OR OSSIA_MAX_ONLY OR OSSIA_PYTHON_ONLY OR OSSIA_NODEJS OR OSSIA_JAVA_ONLY OR OSSIA_UNITY3D)
    return()
  endif()
endif()

include_directories("${CMAKE_CURRENT_LIST_DIR}/catch")

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
get_target_property(OSSIA_PROTOCOLS ossia OSSIA_PROTOCOLS)

### Tests ###
# The export / import macros of the generated export headers on Windows.
add_test(NAME ossia_generate_static_export
  COMMAND "${CMAKE_COMMAND}"
    -S "${CMAKE_CURRENT_SOURCE_DIR}/CMake/GenerateStaticExport"
    -B "${CMAKE_CURRENT_BINARY_DIR}/GenerateStaticExport"
    "-DOSSIA_CMAKE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../cmake")

ossia_add_test(SafeMathTest "${CMAKE_CURRENT_SOURCE_DIR}/Math/SafeMathTest.cpp")
ossia_add_test(FiltersTest  "${CMAKE_CURRENT_SOURCE_DIR}/Math/FiltersTest.cpp")
ossia_add_test(ParseNumberTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/ParseNumberTest.cpp")
ossia_add_test(ThreadStackTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/ThreadStackTest.cpp")
ossia_add_test(SystemAllocTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/SystemAllocTest.cpp")
ossia_add_test(CallGateTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/CallGateTest.cpp")
if(UNIX AND NOT APPLE)
  # With an allocator interposed on the C library's, as LD_PRELOAD does: the
  # system allocator must then be that one, which other modules free with.
  find_library(OSSIA_TEST_JEMALLOC NAMES jemalloc)
  if(OSSIA_TEST_JEMALLOC)
    add_test(NAME ossia_target_SystemAllocTest_preloaded COMMAND ossia_SystemAllocTest)
    set_tests_properties(ossia_target_SystemAllocTest_preloaded
      PROPERTIES ENVIRONMENT "LD_PRELOAD=${OSSIA_TEST_JEMALLOC}")
  endif()
endif()
if(OSSIA_ENABLE_JACK AND TARGET jack AND NOT WIN32)
  ossia_add_test(JackThreadCreatorTest "${CMAKE_CURRENT_SOURCE_DIR}/Audio/JackThreadCreatorTest.cpp")
  target_link_libraries(ossia_JackThreadCreatorTest PRIVATE jack)
endif()
ossia_add_test(HashMapTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/HashMapTest.cpp")
ossia_add_test(LockfreeQueueTest "${CMAKE_CURRENT_SOURCE_DIR}/Misc/LockfreeQueueTest.cpp")
if(OSSIA_MATH_EXPRESSION)
  ossia_add_test(MathExpressionTest "${CMAKE_CURRENT_SOURCE_DIR}/Math/MathExpressionTest.cpp")
endif()
if(OSSIA_ENABLE_FFT)
  ossia_add_test(FFTTest "${CMAKE_CURRENT_SOURCE_DIR}/Audio/FFTTest.cpp")
endif()
ossia_add_test(PresetTest   "${CMAKE_CURRENT_SOURCE_DIR}/Preset/PresetTest.cpp")
ossia_add_test(CueTest      "${CMAKE_CURRENT_SOURCE_DIR}/Preset/CueTest.cpp")
ossia_add_test(AddressTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/AddressTest.cpp")
ossia_add_test(PathTest     "${CMAKE_CURRENT_SOURCE_DIR}/Network/PathTest.cpp")
ossia_add_test(FilterTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/FilterTest.cpp")
ossia_add_test(FuzzyTest    "${CMAKE_CURRENT_SOURCE_DIR}/Network/FuzzyTest.cpp")
ossia_add_test(WSLoggerTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WSLogger.cpp")

if(NOT OSSIA_CI)
  # this test is too slow to run on CI
  ossia_add_test(DeviceTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/DeviceTest.cpp")
endif()


ossia_add_test(OSCTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCTest.cpp")
ossia_add_test(OSCReceiverTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCReceiverTest.cpp")
ossia_add_test(ZeroconfServerFdTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/ZeroconfServerFdTest.cpp")

if(NOT WIN32)
  ossia_add_test(OSC_UnixTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_UnixTest.cpp")
  ossia_add_test(OSC_UDPTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_UDPTest.cpp")
  # A device destroyed while datagrams arrive. Meant to be run under ASan or TSan.
  ossia_add_test(OSCDeviceReleaseUnderTrafficTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCDeviceReleaseUnderTrafficTest.cpp")
  # The same over TCP, Unix stream, serial (a pseudo-terminal) and WebSocket
  ossia_add_test(OSCStreamReleaseUnderTrafficTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCStreamReleaseUnderTrafficTest.cpp")
  ossia_add_test(OSC_TCP_SlipTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_TCP_SlipTest.cpp")
  ossia_add_test(OSC_WS_Test   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_WS_Test.cpp")
  ossia_add_test(WebSocketClientTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketClientTest.cpp")
  ossia_add_test(WebSocketClientFramesTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketClientFramesTest.cpp")
  ossia_add_test(OSC_TCP_SizeTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_TCP_SizeTest.cpp")
  ossia_add_test(OSC_Unix_SlipTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_Unix_SlipTest.cpp")
  ossia_add_test(OSC_Unix_SizeTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_Unix_SizeTest.cpp")
  ossia_add_test(OSC_TCP_CobsTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_TCP_CobsTest.cpp")
  ossia_add_test(OSC_Unix_CobsTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSC_Unix_CobsTest.cpp")
  ossia_add_test(FramingTest         "${CMAKE_CURRENT_SOURCE_DIR}/Network/FramingTest.cpp")
  # Destroying a socket with a read still pending. Meant to be run under ASan.
  ossia_add_test(SocketLifetimeTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/SocketLifetimeTest.cpp")
  ossia_add_test(UDPSocketReopenTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/UDPSocketReopenTest.cpp")
  ossia_add_test(WebSocketSendQueueTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketSendQueueTest.cpp")
  ossia_add_test(EncodingTest        "${CMAKE_CURRENT_SOURCE_DIR}/Network/EncodingTest.cpp")
  ossia_add_test(HttpClientRequestTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/HttpClientRequestTest.cpp")
  ossia_add_test(AddressFamilyTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/AddressFamilyTest.cpp")
endif()

if(OSSIA_PROTOCOL_HID)
  ossia_add_test(HIDReportDescriptorTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/HIDReportDescriptorTest.cpp")
endif()

if(UNIX AND NOT APPLE)
  # SocketCAN. Skips itself at run-time if there is no vcan0 interface.
  ossia_add_test(CanSocketTest       "${CMAKE_CURRENT_SOURCE_DIR}/Network/CanSocketTest.cpp")
endif()

ossia_add_test(NodeTest     "${CMAKE_CURRENT_SOURCE_DIR}/Network/NodeTest.cpp")
ossia_add_test(WrappedNodeTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WrappedNodeTest.cpp")
ossia_add_test(DeviceParameterIndexTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/DeviceParameterIndexTest.cpp")


ossia_add_test(ValueTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ValueTest.cpp")
ossia_add_test(DataspaceTest               "${CMAKE_CURRENT_SOURCE_DIR}/Editor/DataspaceTest.cpp")

if(MSVC AND NOT OSSIA_STATIC)
  add_custom_command(TARGET ossia_PresetTest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:ossia> $<TARGET_FILE_DIR:ossia_PresetTest>
  )
endif()

if(OSSIA_EDITOR)
  ossia_add_test(AutomationTest
      "${CMAKE_CURRENT_SOURCE_DIR}/Editor/AutomationTest.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TestUtils.hpp"
      )

  if(NOT OSSIA_CI)
    # this test is too reliant on specific hardware capabilities to run on travis
    ossia_add_test(ClockTest                 "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ClockTest.cpp")

    # TODO : investigate why this one does not pass on CI
    ossia_add_test(ScenarioAlgoTest            "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioAlgoTest.cpp")
    ossia_add_test(ScenarioTest                "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioTest.cpp")
    ossia_add_test(ScenarioTransportTest       "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioTransportTest.cpp")
    ossia_add_test(LauncherTest                "${CMAKE_CURRENT_SOURCE_DIR}/Editor/LauncherTest.cpp")
    ossia_add_test(ShortLoopTest               "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ShortLoopTest.cpp")
    ossia_add_test(SceneClockTest              "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SceneClockTest.cpp")
    ossia_add_test(SeekTest                    "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SeekTest.cpp")
    ossia_add_test(TrackTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TrackTest.cpp")
    ossia_add_test(SpeedTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/SpeedTest.cpp")
  endif()

  ossia_add_test(ScenarioAllocationTest      "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioAllocationTest.cpp")
  # Catch2 returns 4 when all the cases are skipped, as with a DLL, and 42 when one fails
  set_tests_properties(ossia_target_ScenarioAllocationTest PROPERTIES SKIP_RETURN_CODE 4)
  ossia_add_test(ScenarioLaunchTest          "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioLaunchTest.cpp")
  ossia_add_test(ScenarioTickSizeTest        "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ScenarioTickSizeTest.cpp")
  ossia_add_test(CurveTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/CurveTest.cpp")
  ossia_add_test(CurveSegmentEmptyTest       "${CMAKE_CURRENT_SOURCE_DIR}/Editor/CurveSegment/CurveSegmentEmptyTest.cpp")
  ossia_add_test(CurveSegmentLinearTest      "${CMAKE_CURRENT_SOURCE_DIR}/Editor/CurveSegment/CurveSegmentLinearTest.cpp")
  ossia_add_test(CurveSegmentPowerTest       "${CMAKE_CURRENT_SOURCE_DIR}/Editor/CurveSegment/CurveSegmentPowerTest.cpp")
  ossia_add_test(DomainTest                  "${CMAKE_CURRENT_SOURCE_DIR}/Editor/DomainTest.cpp")
  ossia_add_test(ExpressionTest              "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionTest.cpp")
  ossia_add_test(ExpressionAtomTest          "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionAtomTest.cpp")
  ossia_add_test(ExpressionCompositionTest   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionCompositionTest.cpp")
  ossia_add_test(ExpressionNotTest           "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionNotTest.cpp")
  ossia_add_test(ExpressionObservationLifetimeTest "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionObservationLifetimeTest.cpp")
  ossia_add_test(ExpressionPulseTest         "${CMAKE_CURRENT_SOURCE_DIR}/Editor/ExpressionPulseTest.cpp")
  ossia_add_test(MapperTest                  "${CMAKE_CURRENT_SOURCE_DIR}/Editor/MapperTest.cpp")
  ossia_add_test(MessageTest                 "${CMAKE_CURRENT_SOURCE_DIR}/Editor/MessageTest.cpp")
  ossia_add_test(QuantificationTest          "${CMAKE_CURRENT_SOURCE_DIR}/Editor/QuantificationTest.cpp")
  ossia_add_test(StateTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Editor/StateTest.cpp")
  ossia_add_test(TimedMessagesTest           "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TimedMessagesTest.cpp")
  ossia_add_test(TimeIntervalTest            "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TimeIntervalTest.cpp")
  ossia_add_test(TimeEventTest               "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TimeEventTest.cpp")
  ossia_add_test(TimeSyncTest                "${CMAKE_CURRENT_SOURCE_DIR}/Editor/TimeSyncTest.cpp")
  ossia_add_test(DataspaceMergeTest          "${CMAKE_CURRENT_SOURCE_DIR}/Editor/DataspaceMergeTest.cpp")
endif()

add_executable(ChunkLayoutTest Audio/ChunkLayoutTest.c)
target_include_directories(ChunkLayoutTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
target_compile_features(ChunkLayoutTest PRIVATE c_std_11)
add_test(NAME ChunkLayoutTest COMMAND ChunkLayoutTest)

if(OSSIA_DATAFLOW)
  ossia_add_test(DrLibsConsumer "${CMAKE_CURRENT_SOURCE_DIR}/dr_libs/Consumer.cpp")
  target_link_libraries(ossia_DrLibsConsumer PRIVATE dr_libs::dr_libs)
  set(dr_libs_configure "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_SOURCE_DIR}/dr_libs"
      -B "${CMAKE_CURRENT_BINARY_DIR}/dr_libs" -G "${CMAKE_GENERATOR}"
      "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
  add_test(NAME DrLibsLegacy COMMAND ${dr_libs_configure} -DCOMPATIBLE=OFF -DPARTIAL=OFF)
  add_test(NAME DrLibsCompatible COMMAND ${dr_libs_configure} -DCOMPATIBLE=ON -DPARTIAL=OFF)
  add_test(NAME DrLibsPartial COMMAND ${dr_libs_configure} -DCOMPATIBLE=ON -DPARTIAL=ON)
  set_tests_properties(DrLibsLegacy PROPERTIES FIXTURES_SETUP DrLibsOldHeader)
  set_tests_properties(DrLibsCompatible PROPERTIES
      FIXTURES_REQUIRED DrLibsOldHeader FIXTURES_SETUP DrLibsNewHeader)
  set_tests_properties(DrLibsPartial PROPERTIES FIXTURES_REQUIRED DrLibsNewHeader)

  ossia_add_test(ExecPoolTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/ExecPoolTest.cpp")
  ossia_add_test(ValuePortTest               "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/ValuePortTest.cpp")
  ossia_add_test(InletSourcesTest            "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/InletSourcesTest.cpp")
  ossia_add_test(PortRegistrationTest        "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/PortRegistrationTest.cpp")
  ossia_add_test(OutletUnitTest              "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/OutletUnitTest.cpp")
  ossia_add_test(RestartTest                 "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/RestartTest.cpp")
  ossia_add_test(TickPartsTest               "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TickPartsTest.cpp")
  ossia_add_test(DummyEngineTest             "${CMAKE_CURRENT_SOURCE_DIR}/Audio/DummyEngineTest.cpp")
  ossia_add_test(IntervalGainTest            "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/IntervalGainTest.cpp")
  ossia_add_test(MainGainTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/MainGainTest.cpp")
  ossia_add_test(AudioBusTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/AudioBusTest.cpp")
  ossia_add_test(TelemetryTest               "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TelemetryTest.cpp")
  ossia_add_test(TripleBufferTest            "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TripleBufferTest.cpp")
  ossia_add_test(AudioEngineBetweenTicksTest "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/AudioEngineBetweenTicksTest.cpp")
  ossia_add_test(MidiNodeTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/MidiNodeTest.cpp")
  ossia_add_test(MidiNoteReleaseTest         "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/MidiNoteReleaseTest.cpp")
  ossia_add_test(ForwardNodeTest             "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/ForwardNodeTest.cpp")
  ossia_add_test(BypassTest                  "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/BypassTest.cpp")
  ossia_add_test(DataflowTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/DataflowTest.cpp")
  ossia_add_test(TickMethodTest              "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TickMethodTest.cpp")
  ossia_add_test(EffectLanesTest             "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/EffectLanesTest.cpp")
  ossia_add_test(NoteRackTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/NoteRackTest.cpp")
  ossia_add_test(SequencerSpeedTest          "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/SequencerSpeedTest.cpp")
  ossia_add_test(StepGridTest                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/StepGridTest.cpp")
  ossia_add_test(TokenRequestTest            "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TokenRequestTest.cpp")
  ossia_add_test(SoundTest                   "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/SoundTest.cpp")
  ossia_add_test(WavMetadataTest             "${CMAKE_CURRENT_SOURCE_DIR}/Audio/WavMetadataTest.cpp")
  ossia_add_test(BackwardPlaybackTest        "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/BackwardPlaybackTest.cpp")
  ossia_add_test(BackwardAudioTest           "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/BackwardAudioTest.cpp")
  ossia_add_test(TimingInvariantsTest        "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TimingInvariantsTest.cpp")
  ossia_add_test(TransportPositionTest       "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TransportPositionTest.cpp")
  ossia_add_test(MergeScenesTest             "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/MergeScenesTest.cpp")
  ossia_add_test(DenseSharedPtrMapTest       "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/DenseSharedPtrMapTest.cpp")

  # The Faust nodes are header-only: only the Faust architecture headers are needed.
  find_path(OSSIA_TEST_FAUST_INCLUDE_DIR faust/dsp/poly-llvm-dsp.h)
  if(OSSIA_TEST_FAUST_INCLUDE_DIR)
    ossia_add_test(FaustButtonTest           "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/FaustButtonTest.cpp")
    target_include_directories(ossia_FaustButtonTest PRIVATE "${OSSIA_TEST_FAUST_INCLUDE_DIR}")
    ossia_add_test(FaustBufferTest           "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/FaustBufferTest.cpp")
    target_include_directories(ossia_FaustBufferTest PRIVATE "${OSSIA_TEST_FAUST_INCLUDE_DIR}")
  endif()
  if(TARGET rubberband AND TARGET samplerate)
    target_link_libraries(ossia_SoundTest PRIVATE rubberband samplerate)
    target_link_libraries(ossia_BackwardPlaybackTest PRIVATE rubberband samplerate)
    target_link_libraries(ossia_BackwardAudioTest PRIVATE rubberband samplerate)
  endif()
endif()

if(OSSIA_DATAFLOW)
  ossia_add_test(AudioStretchModeTest        "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/AudioStretchModeTest.cpp")
  ossia_add_test(SoundSyncTest               "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/SoundSyncTest.cpp")
  if(TARGET rubberband AND TARGET samplerate)
    target_link_libraries(ossia_SoundSyncTest PRIVATE rubberband samplerate)
  endif()

  # The libav streaming sound node is header-only: the test brings FFmpeg.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(OSSIA_TEST_LIBAV QUIET IMPORTED_TARGET
      libavcodec libavformat libavutil libswresample libavdevice libswscale)
  endif()
  if(OSSIA_TEST_LIBAV_FOUND)
    ossia_add_test(SoundLibavCodecsTest      "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/SoundLibavCodecsTest.cpp")
    target_link_libraries(ossia_SoundLibavCodecsTest PRIVATE PkgConfig::OSSIA_TEST_LIBAV)
    if(TARGET rubberband AND TARGET samplerate)
      target_link_libraries(ossia_SoundLibavCodecsTest PRIVATE rubberband samplerate)
    endif()
  endif()
endif()

if(OSSIA_QML)
  # The following lines are used to display the QMLs in the project view of IDEs
  SET(QMLS
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/http/http_example.qml"
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/qml/TestDevice.qml"
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/qml/TestDevice2.qml"
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/serial/serial_example.qml"
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/websocket/ws_example.qml"
    "${CMAKE_CURRENT_SOURCE_DIR}/testdata/websocket/ws_icmc.qml"
  )
  add_custom_target(ossia_test_ui_qml SOURCES ${QMLS})

  if(OSSIA_QML_DEVICE)
    ossia_add_test(QtTest                  "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QtDeviceTest.cpp")
    ossia_add_test(QmlTest                 "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlDeviceTest.cpp")
    ossia_add_test(QmlApiTest              "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlApiTest.cpp")
    ossia_add_test(QmlPresetTest           "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlPresetTest.cpp")
    ossia_add_test(JSTest                  "${CMAKE_CURRENT_SOURCE_DIR}/Qt/JSTest.cpp")
  endif()

  ossia_add_test(QmlWebSocketTest        "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlWebSocketTest.cpp")
  ossia_add_test(QmlHttpTest             "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlHttpTest.cpp")

  if(UNIX AND NOT APPLE)
    # Uses a pseudo-terminal as a stand-in for a serial port
    ossia_add_test(QmlSerialTest           "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlSerialTest.cpp")
    # SocketCAN. Skips itself at run-time if there is no vcan0 interface.
    ossia_add_test(QmlCanTest              "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlCanTest.cpp")
  endif()

  if(OSSIA_PROTOCOL_WEBSOCKETS)
    ossia_add_test(WebSocketTest         "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketTest.cpp")
  endif()

  ossia_add_test(QmlTcpInboundTest       "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlTcpInboundTest.cpp")
  if(NOT WIN32)
    ossia_add_test(QmlUnixInboundTest    "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlUnixInboundTest.cpp")
  endif()
  ossia_add_test(QmlWsInboundTest        "${CMAKE_CURRENT_SOURCE_DIR}/Qt/QmlWsInboundTest.cpp")

  if(OSSIA_PROTOCOL_HTTP)
    ossia_add_test(HttpTest              "${CMAKE_CURRENT_SOURCE_DIR}/Network/HttpTest.cpp")
    ossia_add_test(HttpQMLTest              "${CMAKE_CURRENT_SOURCE_DIR}/Network/HttpQMLTest.cpp")
  endif()
endif()

if(OSSIA_PROTOCOL_OSCQUERY)
  # ossia_add_test(HttpRequestTest            "${CMAKE_CURRENT_SOURCE_DIR}/Network/HttpRequestTest.cpp")
  ossia_add_test(WebSocketServerStopTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketServerStopTest.cpp")
  ossia_add_test(OSCQueryTest            "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryTest.cpp")
  ossia_add_test(OSCQueryDeviceTest      "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryDeviceTest.cpp")
  ossia_add_test(OSCQueryColorTest       "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryColorTest.cpp")
  ossia_add_test(OSCQueryDenseTest       "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryDenseTest.cpp")
  ossia_add_test(OSCQueryEchoThreadsTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryEchoThreadsTest.cpp")
  ossia_add_test(OSCQueryAccessTest      "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryAccessTest.cpp")
  ossia_add_test(OSCQuerySenderTest     "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQuerySenderTest.cpp")
  ossia_add_test(OSCQueryStreamingPortTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryStreamingPortTest.cpp")
  ossia_add_test(OSCQueryLocalhostStreamingTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryLocalhostStreamingTest.cpp")
  ossia_add_test(OSCQueryStreamOrderTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryStreamOrderTest.cpp")
  ossia_add_test(OSCValueEncodingTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCValueEncodingTest.cpp")
  ossia_add_test(OSCQueryMirrorHostInfoLockTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryMirrorHostInfoLockTest.cpp")
  if(NOT WIN32)
    ossia_add_test(OSCQueryMirrorAsioTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryMirrorAsioTest.cpp")
    ossia_add_test(OSCQueryMirrorCallbackTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryMirrorCallbackTest.cpp")
  endif()
  ossia_add_test(OSCQuerySetDeviceTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQuerySetDeviceTest.cpp")
  ossia_add_test(OSCQueryStopUdpTest    "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryStopUdpTest.cpp")
  if(OSSIA_CPP)
    ossia_add_test(OSCQueryTreeCallbackTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryTreeCallbackTest.cpp")
    ossia_add_test(OSCQueryValueCallbackTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryValueCallbackTest.cpp")
  endif()
  ossia_add_test(MultiplexTest            "${CMAKE_CURRENT_SOURCE_DIR}/Network/MultiplexTest.cpp")
  ossia_add_test(MultiplexLifecycleTest   "${CMAKE_CURRENT_SOURCE_DIR}/Network/MultiplexLifecycleTest.cpp")
  ossia_add_test(NetworkThreadSafetyTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/NetworkThreadSafetyTest.cpp")
  ossia_add_test(WSMasterApiTest          "${CMAKE_CURRENT_SOURCE_DIR}/Network/WSMasterApiTest.cpp")
  ossia_add_test(WebSocketServerBeastTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketServerBeastTest.cpp")
  ossia_add_test(WebSocketServerBeastCloseTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WebSocketServerBeastCloseTest.cpp")
  ossia_add_test(OSCQueryServerBeastTest  "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryServerBeastTest.cpp")
  ossia_add_test(OSCQueryPortZeroTest     "${CMAKE_CURRENT_SOURCE_DIR}/Network/OSCQueryPortZeroTest.cpp")
  ossia_add_test(OSCQueryRename "Network/OSCQuery_rename.cpp")
endif()

if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
  add_executable(ossia_WSHeaderOnlyClientTest "${CMAKE_CURRENT_SOURCE_DIR}/Network/WSHeaderOnlyClientTest.cpp")
  target_compile_options(ossia_WSHeaderOnlyClientTest PRIVATE ${OSSIA_COMPILE_OPTIONS})
  target_include_directories(ossia_WSHeaderOnlyClientTest PRIVATE "${CMAKE_CURRENT_LIST_DIR}/catch")
  target_link_libraries(ossia_WSHeaderOnlyClientTest PRIVATE Catch2::Catch2WithMain Threads::Threads)
  if(MSVC)
    target_link_libraries(ossia_WSHeaderOnlyClientTest PRIVATE ossia)
  else()
    target_link_libraries(ossia_WSHeaderOnlyClientTest PRIVATE $<COMPILE_ONLY:ossia>)
  endif()
  if(TARGET enable_coverage)
    target_link_libraries(ossia_WSHeaderOnlyClientTest PRIVATE enable_coverage)
  endif()
  if(WIN32)
    target_link_libraries(ossia_WSHeaderOnlyClientTest PRIVATE ws2_32 mswsock)
  endif()
  add_test(NAME ossia_target_WSHeaderOnlyClientTest COMMAND ossia_WSHeaderOnlyClientTest)
endif()

if(OSSIA_PROTOCOL_OSCQUERY AND NOT OSSIA_STATIC AND NOT CMAKE_CROSSCOMPILING
   AND NOT OSSIA_CPP_ONLY AND NOT OSSIA_QML_ONLY)
  add_test(NAME ossia_target_InstallNetworkHeadersTest
    COMMAND "${CMAKE_COMMAND}"
      "-DOSSIA_BINARY_DIR=${ossia_BINARY_DIR}"
      "-DCONSUMER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/Install"
      "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install-consumer"
      "-DGENERATOR=${CMAKE_GENERATOR}"
      "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
      "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
      "-DEXE_LINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}"
      "-DCONFIG=$<CONFIG>"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/Install/run.cmake")
  set_tests_properties(ossia_target_InstallNetworkHeadersTest PROPERTIES TIMEOUT 900)
endif()

if(OSSIA_PROTOCOL_MIDI)
  ossia_add_test(MIDITest             "${CMAKE_CURRENT_SOURCE_DIR}/Network/MIDITest.cpp")
endif()

if(OSSIA_PROTOCOL_ARTNET)
  ossia_add_test(DMXTest                 "${CMAKE_CURRENT_SOURCE_DIR}/Network/DMXTest.cpp")
endif()

if(OSSIA_PROTOCOL_MINUIT)
  ossia_add_test(MinuitTest             "${CMAKE_CURRENT_SOURCE_DIR}/Network/MinuitTest.cpp")
endif()

if(OSSIA_PROTOCOL_PHIDGETS)
  ossia_add_test(PhidgetTest             "${CMAKE_CURRENT_SOURCE_DIR}/Network/PhidgetTest.cpp")
endif()

if(OSSIA_CPP)
  ossia_add_test(Cpp98Test               "${CMAKE_CURRENT_SOURCE_DIR}/CPP/CPP98.cpp")
endif()

if(OSSIA_C)
  ossia_add_test(devices_c  "${CMAKE_CURRENT_SOURCE_DIR}/C/unit-tests/unit-tests-devices.cpp")
  ossia_add_test(api_c      "${CMAKE_CURRENT_SOURCE_DIR}/C/unit-tests/unit-tests-c-api.cpp")
  ossia_add_test(presets_c  "${CMAKE_CURRENT_SOURCE_DIR}/C/unit-tests/unit-tests-presets.cpp")
endif()

### Benchmarks ###

if(OSSIA_BENCHMARKS)
  find_package(benchmark REQUIRED)
  function(ossia_add_bench TESTNAME TESTSRCS)
    add_executable(ossia_${TESTNAME} ${TESTSRCS})
    target_compile_options(ossia_${TESTNAME} PUBLIC ${OSSIA_COMPILE_OPTIONS})
    if(UNIX)
      target_compile_options(ossia_${TESTNAME} PUBLIC -O3 -march=native)
    endif()

    target_link_libraries(ossia_${TESTNAME} PUBLIC ${OSSIA_LINK_OPTIONS} ossia benchmark::benchmark Catch2::Catch2WithMain)

    # add_test(NAME ossia_target_${TESTNAME} COMMAND ossia_${TESTNAME})
  endFunction()

  if(OSSIA_DATAFLOW)
    if(TARGET ${QT_PREFIX}::Core)
      ossia_add_bench(GraphBenchmark              "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/GraphBenchmark.cpp")
      target_link_libraries(ossia_GraphBenchmark PRIVATE ${QT_PREFIX}::Core)
    endif()

    if(TARGET TBB::TBB)
      ossia_add_bench(TBBBenchmark                "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TestTBB.cpp")
      target_link_libraries(TBBBenchmark PRIVATE TBB::TBB)
    endif()

    ossia_add_test(IntervalBenchmark            "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/IntervalBenchmark.cpp")
    ossia_add_bench(AutomationBenchmark         "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/AutomationBenchmark.cpp")
    ossia_add_bench(AutomationFloatBenchmark    "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/AutomationFloatBenchmark.cpp")
    ossia_add_bench(AutomationFloatDataBench    "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/AutomationFloatDataBench.cpp")
    ossia_add_bench(MappingGluttonBenchmark     "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingGluttonBenchmark.cpp")
    ossia_add_bench(MappingStrictBenchmark      "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingStrictBenchmark.cpp")
    ossia_add_bench(MappingStrictDataBenchmark  "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingStrictDataBenchmark.cpp")
    ossia_add_bench(MappingGluttonDataBenchmark "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingGluttonDataBenchmark.cpp")
    ossia_add_bench(MappingBenchmark            "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingBenchmark.cpp")
    ossia_add_bench(MappingDataBenchmark        "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MappingDataBenchmark.cpp")
    ossia_add_bench(OverallBenchmark            "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/OverallBenchmark.cpp")
    ossia_add_bench(CPPTFBenchmark              "${CMAKE_CURRENT_SOURCE_DIR}/Dataflow/TestCPPTF.cpp")
    ossia_add_bench(MixNSines                   "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/MixNSines.cpp")
  endif()

  ossia_add_bench(DeviceBenchmark             "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/DeviceBenchmark.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/Random.hpp")
  ossia_add_bench(DeviceBenchmark_Nsec_client "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/DeviceBenchmark_Nsec_client.cpp")
  ossia_add_bench(DeviceBenchmark_Nsec_server "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/DeviceBenchmark_Nsec_server.cpp")
  ossia_add_bench(DeviceBenchmark_client      "${CMAKE_CURRENT_SOURCE_DIR}/Benchmarks/DeviceBenchmark_client.cpp")
endif()

# A command to copy the test data.
if(MSVC)
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/testdata" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/Debug/")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/testdata" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/Release/")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/testdata" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/")

  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../src/ossia-qt/Ossia" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/Debug/testdata/qml")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../src/ossia-qt/Ossia" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/Release/testdata/qml")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../src/ossia-qt/Ossia" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml")

  file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/Debug/testdata/qml/Ossia/qmldir-testing" "${CMAKE_CURRENT_BINARY_DIR}/Debug/testdata/qml/Ossia/qmldir")
  file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/Release/testdata/qml/Ossia/qmldir-testing" "${CMAKE_CURRENT_BINARY_DIR}/Release/testdata/qml/Ossia/qmldir")
  file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml/Ossia/qmldir-testing" "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml/Ossia/qmldir")
else()
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/testdata" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../src/ossia-qt/Ossia" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml")

  file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml/Ossia/qmldir-testing"
    "${CMAKE_CURRENT_BINARY_DIR}/testdata/qml/Ossia/qmldir")
endif()

# Tests that use fixed ports take a lock for each of them: ctest -j runs at
# the same time only tests that share none. The locks hold within one ctest
# call, not between two builds on one machine. Those marked (read) are read
# from the sources, the others were measured with strace on bind() and
# connect(). The legacy mirror binds 10203 unless it is given a port.
set(OSSIA_TEST_FIXED_PORTS
  "OSCTest:9996,9997"
  "DeviceTest:9996,9997,13579,13580"                          # (read)
  "QtTest:1234,5678"                                          # (read)
  "QmlTest:5678,10203"                                        # (read)
  "MultiplexTest:9996,9997,9998,1234,5678"                     # (read)
  "OSC_TCP_CobsTest:1234"
  "OSC_TCP_SizeTest:1234"
  "OSC_TCP_SlipTest:1234"
  "OSC_UDPTest:4478,9875"
  "OSC_WS_Test:8086"
  "WSLoggerTest:5567"
  "HttpClientRequestTest:19999"
  "SocketLifetimeTest:23451,23452"
  "OSCDeviceReleaseUnderTrafficTest:23461,23471,23481,23491,23501,23511,23512,23521,23522,23531,23532,23541"
  "OSCQueryTest:1234,1246,5678,5696,5697,10000,10001,10020"    # (read)
  "OSCQueryDeviceTest:1234,4567,5678,10203"                   # (read)
  "OSCQueryDenseTest:5478,5678"                               # (read)
  "OSCQueryEchoThreadsTest:1740,5740,11740,11741"             # (read)
  "OSCQueryAccessTest:1770,1771,5770,5771"                    # (read)
  "OSCQuerySenderTest:1730,5730,41730"                        # (read)
  "OSCQueryStreamingPortTest:1814,1815,1816,5814,5815"        # (read)
  "OSCQueryMirrorHostInfoLockTest:1800,5800,10800"            # (read)
  "OSCQuerySetDeviceTest:1796,1797,5796,5797"                 # (read)
  "OSCQueryStopUdpTest:1795,5795"                             # (read)
  "OSCQueryTreeCallbackTest:1234,5678,10203"                  # (read)
  "OSCQueryValueCallbackTest:1234,5678,10203"                 # (read)
  "OSCQueryRename:1234,5678,10001"                            # (read)
  "MinuitTest:13579,13580"                                    # (read)
  "Cpp98Test:1234,5678,10203"                                 # (read)
  "api_c:1745,5745,10203"                                     # (read)
)
foreach(entry ${OSSIA_TEST_FIXED_PORTS})
  string(REPLACE ":" ";" entry "${entry}")
  list(GET entry 0 name)
  list(GET entry 1 ports)
  if(TEST ossia_target_${name})
    string(REPLACE "," ";" ports "${ports}")
    list(TRANSFORM ports PREPEND "port_")
    set_tests_properties(ossia_target_${name} PROPERTIES RESOURCE_LOCK "${ports}")
  endif()
endforeach()

include(CTest)
