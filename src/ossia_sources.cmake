set(API_HEADERS
    ## Editor ##
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/prefix.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/context.hpp"
    
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/algorithms.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/any.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/any_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/apply.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/apply_type.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/audio_spin_mutex.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/buffer_pool.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/callback_container.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/case_insensitive.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/closest_element.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/concepts.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/config.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/constexpr_string_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/destination_index.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/disable_fpe.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/dylib_loader.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/enum_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/flat_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/flat_multimap.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/flat_multiset.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/flat_set.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/flicks.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/fmt.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/for_each.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/for_each_in_tuple.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/hash.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/hash_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/instantiations.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/json.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/json_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/jthread.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/libav.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/locked_container.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/lockfree_queue.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/logger.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/logger_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/math.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/mpl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/murmur3.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/mutex.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/nullable_variant.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/optional.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/packed_struct.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/parse_relax.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/parse_strict.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/pod_vector.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/ptr_container.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/ptr_set.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/regex_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/safe_vec.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/size.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/sleep.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/small_flat_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/small_vector.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/span.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/ssize.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/std_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/string_algorithms.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/string_map.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/string_view.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/thread.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/thread_priority.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/timed_vec.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/timer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/to_string.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/to_tuple.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/triple_buffer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/type_if.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/typelist.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/unique_instance.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/variant.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/yield.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/filters.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/point_tracker.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/tracking.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/safe_math.hpp"
#    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/instantiations.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/misc_visitors.hpp"
    
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/address_scope.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/bundle.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/listening.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/message_origin_identifier.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/message_queue.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/name_validation.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node_attributes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node_functions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/osc_address.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/parameter_data.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/value_callback.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/complex_type.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/debug.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/destination_qualifiers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/device_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/device_parameter_index.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/device_parameter_t.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/extended_types.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/network_logger.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/node_visitor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/parameter_properties.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/path.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/value_bounding.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/value_mapping.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/websocket_log_sink.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/context.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/context_functions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/angle.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/color.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_base.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_base_defs_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_base_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_base_variants.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_parse.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_strong_variants.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_variant_visitors.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_visitors.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_convert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_list.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_merge.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_parse.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_text.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/list_units.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/make_unit.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/make_value.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/distance.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/gain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/orientation.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/position.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/speed.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/time.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/value_with_unit.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/apply_domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/array_domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/clamp_visitors.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/generic_domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/min_max.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/numeric_domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/value_set_domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_base.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_base_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_conversion.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_functions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_variant_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/exceptions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/alias_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/wrapped_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_client.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_client_request.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/local/local.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_common.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_name_table.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/minuit.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/network.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/bundle.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/message_generator.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_0_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_1_extended_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_1_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_common_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_messages.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_packet_processor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_protocol_common.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_receive.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_utils.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_value_write_visitor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/receiver.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/sender.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/osc.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/attributes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/domain_to_json.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/get_query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/html_writer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_reader_detail.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_writer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_writer_detail.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/osc_writer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/oscquery_protocol_common.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/oscquery_units.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/outbound_visitor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/outbound_visitor_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/typetag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/value_to_json.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/host_info.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_client.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_mirror.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_server.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/rate_limiting_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/resolve.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/resolve_transport.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/can_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/cobs_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/configuration.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/encoding.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/fixed_length_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/line_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/no_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/null_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/serial_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/size_prefix_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/slip_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/stx_etx_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/tcp_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/udp_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/unix_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/var_size_prefix_framing.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/websocket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/websocket_client.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/websocket_reply.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/websocket_server.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/sockets/writers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/destination.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/detail/value_conversion_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/detail/value_parse_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/format_value.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/impulse.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_algorithms.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_base.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_comparison.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_conversion.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_hash.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_traits.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value_variant_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/vec.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/zeroconf/zeroconf.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/prefix.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/cue.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/exception.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/preset.hpp"
    )

set(SRCS
    ${API_HEADERS}
#    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/ossia.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/context.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/thread.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/any_map.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/disable_fpe.cpp"
#    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/instantiations.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/context.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/domain_base.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/detail/domain_impl.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/clamp.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/clamp_min.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/clamp_max.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/wrap.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/domain/fold.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/device.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/name_validation.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node_functions.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/node_attributes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/osc_address.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/base/protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/extended_types.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/path.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/complex_type.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/debug.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/device_parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/common/value_mapping.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_device.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/generic_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/generic/alias_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/local/local.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/zeroconf/zeroconf.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/exceptions.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/rate_limiting_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/resolve.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/cue.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/preset.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/preset/exception.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/value/value.cpp"

    #    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/dataspace_visitors.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/dataspace/detail/dataspace_impl.cpp"
)
set_source_files_properties(
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/detail/disable_fpe.cpp"
  PROPERTIES
    SKIP_UNITY_BUILD_INCLUSION ON
    SKIP_PRECOMPILE_HEADERS ON
    COMPILE_OPTIONS
      "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-fno-fast-math>;$<$<CXX_COMPILER_ID:MSVC>:/fp:precise>"
)

set(OSSIA_EDITOR_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/automation/tinyspline.h"
  
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/automation/curve_value_visitor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/automation/tinyspline_util.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/behavior.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/behavior_variant_impl.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_abstract.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/easing.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/easing_helpers.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/empty.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/linear.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/power.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve_segment/sin.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/editor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/exceptions.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_atom.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_bool.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_composition.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_fwd.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_generic.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_not.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_pulse.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/operators.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/loop/loop.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/mapper/detail/mapper_visitor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/clock.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/detail/continuity.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/execution_log.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/quantification.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/scenario.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_event.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_interval.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_process.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_signature.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_sync.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_value.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/control_message.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/detail/state_execution_visitor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/detail/state_flatten_visitor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/detail/state_print_visitor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/flat_state.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/flat_vec_state.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/message.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/state.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/state_element.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/state_element_fwd.hpp"
)

set(OSSIA_EDITOR_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/automation/tinyspline_util.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/curve/curve.cpp"

  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_atom.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_composition.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_generic.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_not.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_bool.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/expression/expression_pulse.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/loop/loop.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/detail/scenario_execution.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/detail/scenario_sync_execution.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/detail/scenario_sync_musical_execution.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/detail/scenario_offset.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/scenario.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_interval.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_event.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_sync.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/time_process.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/clock.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/message.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/state.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/state/state_element.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/exceptions.cpp"

  )

set(OSSIA_C_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia-c.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/log/ossia_log.h"

  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/preset/preset.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/preset/result.h"
    )

set(OSSIA_C_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_utils.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_node.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_device.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_parameter.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_network_context.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_value.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/ossia/ossia_domain.cpp"

  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-c/log/ossia_log.cpp"

    )

set(OSSIA_CPP_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-cpp/ossia-cpp98.hpp"
    )

set(OSSIA_CPP_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-cpp/ossia-cpp98.cpp"
    )

set(OSSIA_OSC_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/osc.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/bundle.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/message_generator.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/receiver.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_receive.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_protocol_common.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/sender.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_messages.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_fwd.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_common_policy.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_0_policy.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_1_policy.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_1_1_extended_policy.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_packet_processor.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_utils.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_value_write_visitor.hpp"

  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/osc/osc_generic_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/osc/osc_factory.hpp"
  )
set(OSSIA_OSC_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/osc.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/osc/detail/osc_messages.cpp"

  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/osc/osc_factory.cpp"
  )

set(OSSIA_MINUIT_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/minuit.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_parser.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_common.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_name_table.hpp"
  )
set(OSSIA_MINUIT_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/minuit.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/minuit/detail/minuit_impl.cpp"
  )

set(OSSIA_MIDI_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_stream.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/detail/channel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/detail/midi_impl.hpp"
    )

set(OSSIA_MIDI_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_device.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/midi/midi_stream.cpp")

set(OSSIA_OSCQUERY_HEADERS

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_client.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_client_request.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/http/http_query_parser.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_server.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_client.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_mirror.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/host_info.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/outbound_visitor.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/outbound_visitor_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/attributes.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/typetag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/get_query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/query_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_parser.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_writer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/html_writer.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_reader_detail.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_writer_detail.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/value_to_json.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/domain_to_json.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/oscquery_units.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/oscquery_protocol_common.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/osc_writer.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/http_requests.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_mirror_asio.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_mirror_asio_dense.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_server_asio.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_client_asio.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/dense/dense_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/dense/dense_protocol_configuration.hpp"
    )

set(OSSIA_OSCQUERY_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_server.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/oscquery_mirror.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_reader_detail.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/json_writer_detail.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/html_writer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/query_parser.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/osc_writer.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/attributes.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/network/oscquery/detail/typetag.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_mirror_asio.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_mirror_asio_dense.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/oscquery/oscquery_server_asio.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/dense/dense_protocol.cpp"
    )

set(OSSIA_HTTP_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/http/http_protocol.hpp")

set(OSSIA_HTTP_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/http/http_protocol.cpp")

set(OSSIA_SERIAL_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/serial/serial_protocol.hpp")

set(OSSIA_SERIAL_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/serial/serial_protocol.cpp"
)

set(OSSIA_PHIDGETS_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/detail/phidgetspp.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/detail/sensors.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_parameter_data.hpp")

set(OSSIA_PHIDGETS_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/phidgets/phidgets_node.cpp")

set(OSSIA_JOYSTICK_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/joystick/game_controller_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/joystick/joystick_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/joystick/joystick_manager.hpp"
  )

set(OSSIA_JOYSTICK_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/joystick/game_controller_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/joystick/joystick_protocol.cpp")

set(OSSIA_HID_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_default_input.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_default_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_device.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_rawinput_reports.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_report_descriptor.hpp"
  )

set(OSSIA_HID_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_default_input.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_default_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_device.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_rawinput_reports.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_report_descriptor.cpp")

if(WIN32)
  list(APPEND OSSIA_HID_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_device_win_rawinput.hpp")
  list(APPEND OSSIA_HID_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/hid/hid_device_win_rawinput.cpp")
endif()

set(OSSIA_LIBMAPPER_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/libmapper/libmapper_protocol.hpp")

set(OSSIA_LIBMAPPER_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/libmapper/libmapper_protocol.cpp")

set(OSSIA_WIIMOTE_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/wiimote/wiimote_parameter.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/wiimote/wiimote_protocol.hpp")

set(OSSIA_WIIMOTE_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/wiimote/wiimote_parameter.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/wiimote/wiimote_protocol.cpp")

set(OSSIA_ARTNET_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_protocol_base.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_parameter.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_led_parameter.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_buffer.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/e131_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmxusbpro_protocol.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/artnet_protocol.hpp"
  )

set(OSSIA_ARTNET_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_protocol_base.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_parameter.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmx_led_parameter.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/e131_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/dmxusbpro_protocol.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/artnet/artnet_protocol.cpp"
)

set(OSSIA_MQTT5_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/mqtt/mqtt_protocol.hpp")

set(OSSIA_MQTT5_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/mqtt/mqtt_protocol.cpp")

set(OSSIA_COAP_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/coap_client_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/coap_server_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/link_format_parser.hpp"
)

set(OSSIA_COAP_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/coap_client_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/coap_server_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/protocols/coap/link_format_parser.cpp"
)



set(OSSIA_WS_CLIENT_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/websocket-generic-client/ws_generic_client_protocol.hpp")

set(OSSIA_WS_CLIENT_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/websocket-generic-client/ws_generic_client_protocol.cpp")

set(OSSIA_QT_HEADERS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/invoke.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qt_utilities.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/js_utilities.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/name_utils.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qt_logger.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/value_metatypes.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device_metatype.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/metatypes.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/matching_type.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/time.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/token_request.hpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/time_value.hpp"
  )

set(OSSIA_QT_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qt_logger.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/js_utilities.cpp"
  )
set(OSSIA_QTQML_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_context.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_engine_functions.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_protocols.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_plugin.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_util.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_can_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_hid_device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_http_request.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_midi_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_midi_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_oauth.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_serial_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_tcp_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_tcp_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_udp_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_udp_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_ump_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_ump_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_unix_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_unix_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_ws_inbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_ws_outbound_socket.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/utils.hpp"
)

set(OSSIA_QTQML_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/protocols/qml_oauth.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_context.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_engine_functions.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_protocols.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/qml_plugin.cpp"
)
set(OSSIA_QML_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/Binding.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/Callback.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/MidiSink.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/MidiSource.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/Node.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/OSC.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/OSCQueryClient.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/OSCQueryServer.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/qmldir"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/Reader.qml"
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/Ossia/Writer.qml"
  )


set(OSSIA_QT_DEVICE_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_property.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_signal.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_property_reader.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_model_property.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_node_base.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_logger.hpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_object_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_property_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_device.hpp"
    )

set(OSSIA_QT_DEVICE_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_device.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_property.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_signal.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_property_reader.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_model_property.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_node_base.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qml_logger.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_object_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_property_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/device/qt_device.cpp"
    )

set(OSSIA_QT_SCORE_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_autom.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_cond.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_interval.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_mapping.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_state.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_sync.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_scenario.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_exec.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_loop.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_script.hpp"
    )

set(OSSIA_QT_SCORE_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_autom.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_cond.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_interval.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_mapping.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_state.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_sync.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_scenario.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_exec.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_loop.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia-qt/score/qml_script.cpp"
)

set(OSSIA_DATAFLOW_HEADERS
    
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/alsa_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/asio_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_device.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_engine.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_tick.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/drwav_handle.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/drwav_write_handle.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/write_loop_wav.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/dummy_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/fade.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/fft.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/meters.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/jack_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/libasound.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/miniaudio_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/pipewire_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/portaudio_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/pulseaudio_protocol.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/sdl_protocol.hpp"
    
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/audio_lock.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/audio_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/audio_stretch_mode.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/bench_state.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/connection.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/control_inlets.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/data.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/data_copy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/dataflow.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/dataflow_fwd.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/exec_state_facade.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/default_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/direct_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/execution_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/local_state_execution_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/merged_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/ordered_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/priorized_policy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/pull_visitors.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/to_state_element.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution_state.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/exec_pool.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/float_to_sample.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/for_each_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/fx_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/geometry_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/breadth_first_search.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_interface.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_ordering.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_parallel.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_parallel_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_static.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph_utils.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/node_executors.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/small_graph.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/tick_methods.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/tick_setup.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/transitive_closure.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph_edge.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph_edge_helpers.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/midi_note_tracker.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/midi_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/node_chain_process.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/node_process.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/node_process_raw.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/automation.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/dummy.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/faust/faust_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/faust/faust_utils.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/forward_node.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/gain.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/gradient.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/input.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/mapping.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/media.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/merger.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/messages.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/metronome.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/midi.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/percentage.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/rand_float.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/simple_mapper.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sine.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_impl.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_libav.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_mmap.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_ref.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_sampler.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/sound_utils.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/spline.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/spline/spline2d.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/spline/spline3d.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/state.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/step.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/timestretch/r8b_stretcher.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/timestretch/raw_stretcher.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/timestretch/repitch_stretcher.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/timestretch/rubberband_stretcher.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/telemetry.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/safe_nodes/port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/safe_nodes/tick_policies.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/sample_to_float.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/texture_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/timed_value.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/token_request.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/token_request_format.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/transport.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/typed_value.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/value_port.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/value_vector.hpp"
)

set(OSSIA_DATAFLOW_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_parameter.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_protocol.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_device.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/audio_engine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/fade.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/execution_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/default_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/direct_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/local_state_execution_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/merged_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/ordered_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution/priorized_policy.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/data.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/geometry_port.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/port.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/telemetry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph_node.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/execution_state.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/nodes/state.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/control_inlets.cpp"

    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/dataflow/graph/graph.cpp"
)


set(OSSIA_GFX_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/gfx/texture_parameter.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/gfx/port_index.hpp"
)

set(OSSIA_GFX_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/gfx/texture_parameter.cpp"
)

set(OSSIA_EXECLOG_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/execution_log.hpp"
)

set(OSSIA_EXECLOG_SRCS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/editor/scenario/execution_log.cpp"
)

set(OSSIA_FFT_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/fft.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/meters.hpp"
)

set(OSSIA_FFT_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/audio/fft.cpp"
)

set(OSSIA_EXPR_HEADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/math_expression.hpp"
)

set(OSSIA_EXPR_SRCS
  "${CMAKE_CURRENT_SOURCE_DIR}/ossia/math/math_expression.cpp"
)
