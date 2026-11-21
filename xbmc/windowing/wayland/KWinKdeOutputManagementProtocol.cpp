#include "KWinKdeOutputProtocol.h"
#include "KWinKdeOutputManagementProtocol.h"

using namespace wayland;
using namespace wayland::detail;

const wl_interface* kde_output_management_v2_interface_create_configuration_request[1] = {
  &kde_output_configuration_v2_interface,
};

const wl_interface* kde_output_management_v2_interface_create_mode_list_request[1] = {
  &kde_mode_list_v2_interface,
};

const wl_message kde_output_management_v2_interface_requests[2] = {
  {
    "create_configuration",
    "n",
    kde_output_management_v2_interface_create_configuration_request,
  },
  {
    "create_mode_list",
    "n",
    kde_output_management_v2_interface_create_mode_list_request,
  },
};

const wl_message kde_output_management_v2_interface_events[0] = {
};

const wl_interface wayland::detail::kde_output_management_v2_interface =
  {
    "kde_output_management_v2",
    22,
    2,
    kde_output_management_v2_interface_requests,
    0,
    kde_output_management_v2_interface_events,
  };

const wl_interface* kde_output_configuration_v2_interface_enable_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_mode_request[2] = {
  &kde_output_device_v2_interface,
  &kde_output_device_mode_v2_interface,
};

const wl_interface* kde_output_configuration_v2_interface_transform_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_position_request[3] = {
  &kde_output_device_v2_interface,
  nullptr,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_scale_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_apply_request[0] = {
};

const wl_interface* kde_output_configuration_v2_interface_destroy_request[0] = {
};

const wl_interface* kde_output_configuration_v2_interface_overscan_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_vrr_policy_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_rgb_range_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_primary_output_request[1] = {
  &kde_output_device_v2_interface,
};

const wl_interface* kde_output_configuration_v2_interface_set_priority_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_high_dynamic_range_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_sdr_brightness_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_wide_color_gamut_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_auto_rotate_policy_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_icc_profile_path_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_brightness_overrides_request[4] = {
  &kde_output_device_v2_interface,
  nullptr,
  nullptr,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_sdr_gamut_wideness_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_color_profile_source_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_brightness_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_color_power_tradeoff_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_dimming_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_replication_source_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_ddc_ci_allowed_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_max_bits_per_color_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_edr_policy_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_sharpness_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_custom_modes_request[2] = {
  &kde_output_device_v2_interface,
  &kde_mode_list_v2_interface,
};

const wl_interface* kde_output_configuration_v2_interface_set_auto_brightness_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_hdr_icc_profile_path_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_hdr_color_profile_source_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_set_abm_level_request[2] = {
  &kde_output_device_v2_interface,
  nullptr,
};

const wl_interface* kde_output_configuration_v2_interface_applied_event[0] = {
};

const wl_interface* kde_output_configuration_v2_interface_failed_event[0] = {
};

const wl_interface* kde_output_configuration_v2_interface_failure_reason_event[1] = {
  nullptr,
};

const wl_message kde_output_configuration_v2_interface_requests[33] = {
  {
    "enable",
    "oi",
    kde_output_configuration_v2_interface_enable_request,
  },
  {
    "mode",
    "oo",
    kde_output_configuration_v2_interface_mode_request,
  },
  {
    "transform",
    "oi",
    kde_output_configuration_v2_interface_transform_request,
  },
  {
    "position",
    "oii",
    kde_output_configuration_v2_interface_position_request,
  },
  {
    "scale",
    "of",
    kde_output_configuration_v2_interface_scale_request,
  },
  {
    "apply",
    "",
    kde_output_configuration_v2_interface_apply_request,
  },
  {
    "destroy",
    "",
    kde_output_configuration_v2_interface_destroy_request,
  },
  {
    "overscan",
    "ou",
    kde_output_configuration_v2_interface_overscan_request,
  },
  {
    "set_vrr_policy",
    "ou",
    kde_output_configuration_v2_interface_set_vrr_policy_request,
  },
  {
    "set_rgb_range",
    "ou",
    kde_output_configuration_v2_interface_set_rgb_range_request,
  },
  {
    "set_primary_output",
    "2o",
    kde_output_configuration_v2_interface_set_primary_output_request,
  },
  {
    "set_priority",
    "3ou",
    kde_output_configuration_v2_interface_set_priority_request,
  },
  {
    "set_high_dynamic_range",
    "4ou",
    kde_output_configuration_v2_interface_set_high_dynamic_range_request,
  },
  {
    "set_sdr_brightness",
    "4ou",
    kde_output_configuration_v2_interface_set_sdr_brightness_request,
  },
  {
    "set_wide_color_gamut",
    "4ou",
    kde_output_configuration_v2_interface_set_wide_color_gamut_request,
  },
  {
    "set_auto_rotate_policy",
    "5ou",
    kde_output_configuration_v2_interface_set_auto_rotate_policy_request,
  },
  {
    "set_icc_profile_path",
    "6os",
    kde_output_configuration_v2_interface_set_icc_profile_path_request,
  },
  {
    "set_brightness_overrides",
    "7oiii",
    kde_output_configuration_v2_interface_set_brightness_overrides_request,
  },
  {
    "set_sdr_gamut_wideness",
    "7ou",
    kde_output_configuration_v2_interface_set_sdr_gamut_wideness_request,
  },
  {
    "set_color_profile_source",
    "8ou",
    kde_output_configuration_v2_interface_set_color_profile_source_request,
  },
  {
    "set_brightness",
    "9ou",
    kde_output_configuration_v2_interface_set_brightness_request,
  },
  {
    "set_color_power_tradeoff",
    "10ou",
    kde_output_configuration_v2_interface_set_color_power_tradeoff_request,
  },
  {
    "set_dimming",
    "11ou",
    kde_output_configuration_v2_interface_set_dimming_request,
  },
  {
    "set_replication_source",
    "13os",
    kde_output_configuration_v2_interface_set_replication_source_request,
  },
  {
    "set_ddc_ci_allowed",
    "14ou",
    kde_output_configuration_v2_interface_set_ddc_ci_allowed_request,
  },
  {
    "set_max_bits_per_color",
    "15ou",
    kde_output_configuration_v2_interface_set_max_bits_per_color_request,
  },
  {
    "set_edr_policy",
    "16ou",
    kde_output_configuration_v2_interface_set_edr_policy_request,
  },
  {
    "set_sharpness",
    "17ou",
    kde_output_configuration_v2_interface_set_sharpness_request,
  },
  {
    "set_custom_modes",
    "18oo",
    kde_output_configuration_v2_interface_set_custom_modes_request,
  },
  {
    "set_auto_brightness",
    "19ou",
    kde_output_configuration_v2_interface_set_auto_brightness_request,
  },
  {
    "set_hdr_icc_profile_path",
    "20os",
    kde_output_configuration_v2_interface_set_hdr_icc_profile_path_request,
  },
  {
    "set_hdr_color_profile_source",
    "20ou",
    kde_output_configuration_v2_interface_set_hdr_color_profile_source_request,
  },
  {
    "set_abm_level",
    "21ou",
    kde_output_configuration_v2_interface_set_abm_level_request,
  },
};

const wl_message kde_output_configuration_v2_interface_events[3] = {
  {
    "applied",
    "",
    kde_output_configuration_v2_interface_applied_event,
  },
  {
    "failed",
    "",
    kde_output_configuration_v2_interface_failed_event,
  },
  {
    "failure_reason",
    "12s",
    kde_output_configuration_v2_interface_failure_reason_event,
  },
};

const wl_interface wayland::detail::kde_output_configuration_v2_interface =
  {
    "kde_output_configuration_v2",
    22,
    33,
    kde_output_configuration_v2_interface_requests,
    3,
    kde_output_configuration_v2_interface_events,
  };

const wl_interface* kde_mode_list_v2_interface_destroy_request[0] = {
};

const wl_interface* kde_mode_list_v2_interface_add_mode_request[0] = {
};

const wl_interface* kde_mode_list_v2_interface_set_resolution_request[2] = {
  nullptr,
  nullptr,
};

const wl_interface* kde_mode_list_v2_interface_set_refresh_rate_request[1] = {
  nullptr,
};

const wl_interface* kde_mode_list_v2_interface_set_reduced_blanking_request[1] = {
  nullptr,
};

const wl_interface* kde_mode_list_v2_interface_add_cvt_request[12] = {
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
  nullptr,
};

const wl_message kde_mode_list_v2_interface_requests[6] = {
  {
    "destroy",
    "",
    kde_mode_list_v2_interface_destroy_request,
  },
  {
    "add_mode",
    "",
    kde_mode_list_v2_interface_add_mode_request,
  },
  {
    "set_resolution",
    "uu",
    kde_mode_list_v2_interface_set_resolution_request,
  },
  {
    "set_refresh_rate",
    "u",
    kde_mode_list_v2_interface_set_refresh_rate_request,
  },
  {
    "set_reduced_blanking",
    "u",
    kde_mode_list_v2_interface_set_reduced_blanking_request,
  },
  {
    "add_cvt",
    "22uuuuuuuuuuuu",
    kde_mode_list_v2_interface_add_cvt_request,
  },
};

const wl_message kde_mode_list_v2_interface_events[0] = {
};

const wl_interface wayland::detail::kde_mode_list_v2_interface =
  {
    "kde_mode_list_v2",
    22,
    6,
    kde_mode_list_v2_interface_requests,
    0,
    kde_mode_list_v2_interface_events,
  };

kde_output_management_v2_t::kde_output_management_v2_t(const proxy_t &p)
  : proxy_t(p)
{
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
    }
  set_interface(&kde_output_management_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_management_v2_t(p); });
}

kde_output_management_v2_t::kde_output_management_v2_t()
{
  set_interface(&kde_output_management_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_management_v2_t(p); });
}

kde_output_management_v2_t::kde_output_management_v2_t(kde_output_management_v2 *p, wrapper_type t)
  : proxy_t(reinterpret_cast<wl_proxy*> (p), t){
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
    }
  set_interface(&kde_output_management_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_management_v2_t(p); });
}

kde_output_management_v2_t::kde_output_management_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/)
  : proxy_t(wrapped_proxy, construct_proxy_wrapper_tag()){
  set_interface(&kde_output_management_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_management_v2_t(p); });
}

kde_output_management_v2_t kde_output_management_v2_t::proxy_create_wrapper()
{
  return {*this, construct_proxy_wrapper_tag()};
}

const std::string kde_output_management_v2_t::interface_name = "kde_output_management_v2";

kde_output_management_v2_t::operator kde_output_management_v2*() const
{
  return reinterpret_cast<kde_output_management_v2*> (c_ptr());
}

kde_output_configuration_v2_t kde_output_management_v2_t::create_configuration()
{
  proxy_t p = marshal_constructor(0U, &kde_output_configuration_v2_interface, nullptr);
  return kde_output_configuration_v2_t(p);
}


kde_mode_list_v2_t kde_output_management_v2_t::create_mode_list()
{
  proxy_t p = marshal_constructor(1U, &kde_mode_list_v2_interface, nullptr);
  return kde_mode_list_v2_t(p);
}


int kde_output_management_v2_t::dispatcher(uint32_t opcode, const std::vector<any>& args, const std::shared_ptr<detail::events_base_t>& e)
{
  return 0;
}

kde_output_configuration_v2_t::kde_output_configuration_v2_t(const proxy_t &p)
  : proxy_t(p)
{
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
      set_destroy_opcode(6U);
    }
  set_interface(&kde_output_configuration_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_configuration_v2_t(p); });
}

kde_output_configuration_v2_t::kde_output_configuration_v2_t()
{
  set_interface(&kde_output_configuration_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_configuration_v2_t(p); });
}

kde_output_configuration_v2_t::kde_output_configuration_v2_t(kde_output_configuration_v2 *p, wrapper_type t)
  : proxy_t(reinterpret_cast<wl_proxy*> (p), t){
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
      set_destroy_opcode(6U);
    }
  set_interface(&kde_output_configuration_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_configuration_v2_t(p); });
}

kde_output_configuration_v2_t::kde_output_configuration_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/)
  : proxy_t(wrapped_proxy, construct_proxy_wrapper_tag()){
  set_interface(&kde_output_configuration_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_output_configuration_v2_t(p); });
}

kde_output_configuration_v2_t kde_output_configuration_v2_t::proxy_create_wrapper()
{
  return {*this, construct_proxy_wrapper_tag()};
}

const std::string kde_output_configuration_v2_t::interface_name = "kde_output_configuration_v2";

kde_output_configuration_v2_t::operator kde_output_configuration_v2*() const
{
  return reinterpret_cast<kde_output_configuration_v2*> (c_ptr());
}

void kde_output_configuration_v2_t::enable(kde_output_device_v2_t const& outputdevice, int32_t enable)
{
  marshal(0U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, enable);
}


void kde_output_configuration_v2_t::mode(kde_output_device_v2_t const& outputdevice, kde_output_device_mode_v2_t const& mode)
{
  marshal(1U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, mode.proxy_has_object() ? reinterpret_cast<wl_object*>(mode.c_ptr()) : nullptr);
}


void kde_output_configuration_v2_t::transform(kde_output_device_v2_t const& outputdevice, int32_t transform)
{
  marshal(2U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, transform);
}


void kde_output_configuration_v2_t::position(kde_output_device_v2_t const& outputdevice, int32_t x, int32_t y)
{
  marshal(3U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, x, y);
}


void kde_output_configuration_v2_t::scale(kde_output_device_v2_t const& outputdevice, double scale)
{
  marshal(4U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, scale);
}


void kde_output_configuration_v2_t::apply()
{
  marshal(5U);
}


void kde_output_configuration_v2_t::overscan(kde_output_device_v2_t const& outputdevice, uint32_t overscan)
{
  marshal(7U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, overscan);
}


void kde_output_configuration_v2_t::set_vrr_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_vrr_policy const& policy)
{
  marshal(8U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(policy));
}


void kde_output_configuration_v2_t::set_rgb_range(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_rgb_range const& rgb_range)
{
  marshal(9U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(rgb_range));
}


void kde_output_configuration_v2_t::set_primary_output(kde_output_device_v2_t const& output)
{
  marshal(10U, output.proxy_has_object() ? reinterpret_cast<wl_object*>(output.c_ptr()) : nullptr);
}

bool kde_output_configuration_v2_t::can_set_primary_output() const
{
  return (get_version() >= set_primary_output_since_version);
}


void kde_output_configuration_v2_t::set_priority(kde_output_device_v2_t const& outputdevice, uint32_t priority)
{
  marshal(11U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, priority);
}

bool kde_output_configuration_v2_t::can_set_priority() const
{
  return (get_version() >= set_priority_since_version);
}


void kde_output_configuration_v2_t::set_high_dynamic_range(kde_output_device_v2_t const& outputdevice, uint32_t enable_hdr)
{
  marshal(12U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, enable_hdr);
}

bool kde_output_configuration_v2_t::can_set_high_dynamic_range() const
{
  return (get_version() >= set_high_dynamic_range_since_version);
}


void kde_output_configuration_v2_t::set_sdr_brightness(kde_output_device_v2_t const& outputdevice, uint32_t sdr_brightness)
{
  marshal(13U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, sdr_brightness);
}

bool kde_output_configuration_v2_t::can_set_sdr_brightness() const
{
  return (get_version() >= set_sdr_brightness_since_version);
}


void kde_output_configuration_v2_t::set_wide_color_gamut(kde_output_device_v2_t const& outputdevice, uint32_t enable_wcg)
{
  marshal(14U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, enable_wcg);
}

bool kde_output_configuration_v2_t::can_set_wide_color_gamut() const
{
  return (get_version() >= set_wide_color_gamut_since_version);
}


void kde_output_configuration_v2_t::set_auto_rotate_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_auto_rotate_policy const& policy)
{
  marshal(15U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(policy));
}

bool kde_output_configuration_v2_t::can_set_auto_rotate_policy() const
{
  return (get_version() >= set_auto_rotate_policy_since_version);
}


void kde_output_configuration_v2_t::set_icc_profile_path(kde_output_device_v2_t const& outputdevice, std::string const& profile_path)
{
  marshal(16U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, profile_path);
}

bool kde_output_configuration_v2_t::can_set_icc_profile_path() const
{
  return (get_version() >= set_icc_profile_path_since_version);
}


void kde_output_configuration_v2_t::set_brightness_overrides(kde_output_device_v2_t const& outputdevice, int32_t max_peak_brightness, int32_t max_frame_average_brightness, int32_t min_brightness)
{
  marshal(17U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, max_peak_brightness, max_frame_average_brightness, min_brightness);
}

bool kde_output_configuration_v2_t::can_set_brightness_overrides() const
{
  return (get_version() >= set_brightness_overrides_since_version);
}


void kde_output_configuration_v2_t::set_sdr_gamut_wideness(kde_output_device_v2_t const& outputdevice, uint32_t gamut_wideness)
{
  marshal(18U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, gamut_wideness);
}

bool kde_output_configuration_v2_t::can_set_sdr_gamut_wideness() const
{
  return (get_version() >= set_sdr_gamut_wideness_since_version);
}


void kde_output_configuration_v2_t::set_color_profile_source(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_profile_source const& color_profile_source)
{
  marshal(19U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(color_profile_source));
}

bool kde_output_configuration_v2_t::can_set_color_profile_source() const
{
  return (get_version() >= set_color_profile_source_since_version);
}


void kde_output_configuration_v2_t::set_brightness(kde_output_device_v2_t const& outputdevice, uint32_t brightness)
{
  marshal(20U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, brightness);
}

bool kde_output_configuration_v2_t::can_set_brightness() const
{
  return (get_version() >= set_brightness_since_version);
}


void kde_output_configuration_v2_t::set_color_power_tradeoff(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_power_tradeoff const& preference)
{
  marshal(21U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(preference));
}

bool kde_output_configuration_v2_t::can_set_color_power_tradeoff() const
{
  return (get_version() >= set_color_power_tradeoff_since_version);
}


void kde_output_configuration_v2_t::set_dimming(kde_output_device_v2_t const& outputdevice, uint32_t multiplier)
{
  marshal(22U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, multiplier);
}

bool kde_output_configuration_v2_t::can_set_dimming() const
{
  return (get_version() >= set_dimming_since_version);
}


void kde_output_configuration_v2_t::set_replication_source(kde_output_device_v2_t const& outputdevice, std::string const& source)
{
  marshal(23U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, source);
}

bool kde_output_configuration_v2_t::can_set_replication_source() const
{
  return (get_version() >= set_replication_source_since_version);
}


void kde_output_configuration_v2_t::set_ddc_ci_allowed(kde_output_device_v2_t const& outputdevice, uint32_t allowed)
{
  marshal(24U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, allowed);
}

bool kde_output_configuration_v2_t::can_set_ddc_ci_allowed() const
{
  return (get_version() >= set_ddc_ci_allowed_since_version);
}


void kde_output_configuration_v2_t::set_max_bits_per_color(kde_output_device_v2_t const& outputdevice, uint32_t max_bpc)
{
  marshal(25U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, max_bpc);
}

bool kde_output_configuration_v2_t::can_set_max_bits_per_color() const
{
  return (get_version() >= set_max_bits_per_color_since_version);
}


void kde_output_configuration_v2_t::set_edr_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_edr_policy const& policy)
{
  marshal(26U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(policy));
}

bool kde_output_configuration_v2_t::can_set_edr_policy() const
{
  return (get_version() >= set_edr_policy_since_version);
}


void kde_output_configuration_v2_t::set_sharpness(kde_output_device_v2_t const& outputdevice, uint32_t sharpness)
{
  marshal(27U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, sharpness);
}

bool kde_output_configuration_v2_t::can_set_sharpness() const
{
  return (get_version() >= set_sharpness_since_version);
}


void kde_output_configuration_v2_t::set_custom_modes(kde_output_device_v2_t const& outputdevice, kde_mode_list_v2_t const& modes)
{
  marshal(28U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, modes.proxy_has_object() ? reinterpret_cast<wl_object*>(modes.c_ptr()) : nullptr);
}

bool kde_output_configuration_v2_t::can_set_custom_modes() const
{
  return (get_version() >= set_custom_modes_since_version);
}


void kde_output_configuration_v2_t::set_auto_brightness(kde_output_device_v2_t const& outputdevice, uint32_t enabled)
{
  marshal(29U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, enabled);
}

bool kde_output_configuration_v2_t::can_set_auto_brightness() const
{
  return (get_version() >= set_auto_brightness_since_version);
}


void kde_output_configuration_v2_t::set_hdr_icc_profile_path(kde_output_device_v2_t const& outputdevice, std::string const& profile_path)
{
  marshal(30U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, profile_path);
}

bool kde_output_configuration_v2_t::can_set_hdr_icc_profile_path() const
{
  return (get_version() >= set_hdr_icc_profile_path_since_version);
}


void kde_output_configuration_v2_t::set_hdr_color_profile_source(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_profile_source const& color_profile_source)
{
  marshal(31U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, static_cast<uint32_t>(color_profile_source));
}

bool kde_output_configuration_v2_t::can_set_hdr_color_profile_source() const
{
  return (get_version() >= set_hdr_color_profile_source_since_version);
}


void kde_output_configuration_v2_t::set_abm_level(kde_output_device_v2_t const& outputdevice, uint32_t level)
{
  marshal(32U, outputdevice.proxy_has_object() ? reinterpret_cast<wl_object*>(outputdevice.c_ptr()) : nullptr, level);
}

bool kde_output_configuration_v2_t::can_set_abm_level() const
{
  return (get_version() >= set_abm_level_since_version);
}


std::function<void()> &kde_output_configuration_v2_t::on_applied()
{
  return std::static_pointer_cast<events_t>(get_events())->applied;
}

std::function<void()> &kde_output_configuration_v2_t::on_failed()
{
  return std::static_pointer_cast<events_t>(get_events())->failed;
}

std::function<void(std::string)> &kde_output_configuration_v2_t::on_failure_reason()
{
  return std::static_pointer_cast<events_t>(get_events())->failure_reason;
}

int kde_output_configuration_v2_t::dispatcher(uint32_t opcode, const std::vector<any>& args, const std::shared_ptr<detail::events_base_t>& e)
{
  std::shared_ptr<events_t> events = std::static_pointer_cast<events_t>(e);
  switch(opcode)
    {
    case 0:
      if(events->applied) events->applied();
      break;
    case 1:
      if(events->failed) events->failed();
      break;
    case 2:
      if(events->failure_reason) events->failure_reason(args[0].get<std::string>());
      break;
    }
  return 0;
}








kde_mode_list_v2_t::kde_mode_list_v2_t(const proxy_t &p)
  : proxy_t(p)
{
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
      set_destroy_opcode(0U);
    }
  set_interface(&kde_mode_list_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_mode_list_v2_t(p); });
}

kde_mode_list_v2_t::kde_mode_list_v2_t()
{
  set_interface(&kde_mode_list_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_mode_list_v2_t(p); });
}

kde_mode_list_v2_t::kde_mode_list_v2_t(kde_mode_list_v2 *p, wrapper_type t)
  : proxy_t(reinterpret_cast<wl_proxy*> (p), t){
  if(proxy_has_object() && get_wrapper_type() == wrapper_type::standard)
    {
      set_events(std::shared_ptr<detail::events_base_t>(new events_t), dispatcher);
      set_destroy_opcode(0U);
    }
  set_interface(&kde_mode_list_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_mode_list_v2_t(p); });
}

kde_mode_list_v2_t::kde_mode_list_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/)
  : proxy_t(wrapped_proxy, construct_proxy_wrapper_tag()){
  set_interface(&kde_mode_list_v2_interface);
  set_copy_constructor([] (const proxy_t &p) -> proxy_t
    { return kde_mode_list_v2_t(p); });
}

kde_mode_list_v2_t kde_mode_list_v2_t::proxy_create_wrapper()
{
  return {*this, construct_proxy_wrapper_tag()};
}

const std::string kde_mode_list_v2_t::interface_name = "kde_mode_list_v2";

kde_mode_list_v2_t::operator kde_mode_list_v2*() const
{
  return reinterpret_cast<kde_mode_list_v2*> (c_ptr());
}

void kde_mode_list_v2_t::add_mode()
{
  marshal(1U);
}


void kde_mode_list_v2_t::set_resolution(uint32_t width, uint32_t height)
{
  marshal(2U, width, height);
}


void kde_mode_list_v2_t::set_refresh_rate(uint32_t rate)
{
  marshal(3U, rate);
}


void kde_mode_list_v2_t::set_reduced_blanking(uint32_t reduced)
{
  marshal(4U, reduced);
}


void kde_mode_list_v2_t::add_cvt(uint32_t dot_clock, uint32_t hdisplay, uint32_t hsync_start, uint32_t hsync_end, uint32_t htotal, uint32_t hskew, uint32_t vdisplay, uint32_t vsync_start, uint32_t vsync_end, uint32_t vtotal, uint32_t vscan, uint32_t flags)
{
  marshal(5U, dot_clock, hdisplay, hsync_start, hsync_end, htotal, hskew, vdisplay, vsync_start, vsync_end, vtotal, vscan, flags);
}

bool kde_mode_list_v2_t::can_add_cvt() const
{
  return (get_version() >= add_cvt_since_version);
}


int kde_mode_list_v2_t::dispatcher(uint32_t opcode, const std::vector<any>& args, const std::shared_ptr<detail::events_base_t>& e)
{
  return 0;
}



