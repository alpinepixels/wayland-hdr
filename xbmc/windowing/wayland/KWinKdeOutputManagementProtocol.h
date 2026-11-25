#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <wayland-client.hpp>

struct kde_output_management_v2;
struct kde_output_configuration_v2;
struct kde_mode_list_v2;

namespace wayland
{
class kde_output_management_v2_t;
class kde_output_configuration_v2_t;
enum class kde_output_configuration_v2_error : uint32_t;
enum class kde_output_configuration_v2_vrr_policy : uint32_t;
enum class kde_output_configuration_v2_rgb_range : uint32_t;
enum class kde_output_configuration_v2_auto_rotate_policy : uint32_t;
enum class kde_output_configuration_v2_color_profile_source : uint32_t;
enum class kde_output_configuration_v2_color_power_tradeoff : uint32_t;
enum class kde_output_configuration_v2_edr_policy : uint32_t;
class kde_mode_list_v2_t;
enum class kde_mode_list_v2_error : uint32_t;

namespace detail
{
  extern const wl_interface kde_output_management_v2_interface;
  extern const wl_interface kde_output_configuration_v2_interface;
  extern const wl_interface kde_mode_list_v2_interface;
}

/** \brief configuration of server outputs through clients

    This interface enables clients to set properties of output devices for screen
    configuration purposes via the server. To this end output devices are referenced
    by global kde_output_device_v2 objects.

    outputmanagement (wl_global)
    --------------------------
    request:
    * create_configuration -> outputconfiguration (wl_resource)

    outputconfiguration (wl_resource)
    --------------------------
    requests:
    * enable(outputdevice, bool)
    * mode(outputdevice, mode)
    * transformation(outputdevice, flag)
    * position(outputdevice, x, y)
    * apply

    events:
    * applied
    * failed

    The server registers one outputmanagement object as a global object. In order
    to configure outputs a client requests create_configuration, which provides a
    resource referencing an outputconfiguration for one-time configuration. That
    way the server knows which requests belong together and can group them by that.

    On the outputconfiguration object the client calls for each output whether the
    output should be enabled, which mode should be set (by referencing the mode from
    the list of announced modes) and the output's global position. Once all outputs
    are configured that way, the client calls apply.
    At that point and not earlier the server should try to apply the configuration.
    If this succeeds the server emits the applied signal, otherwise the failed
    signal, such that the configuring client is noticed about the success of its
    configuration request.

    Through this design the interface enables atomic output configuration changes if
    internally supported by the server.

    Warning! The protocol described in this file is a desktop environment implementation
    detail. Regular clients must not use this protocol. Backward incompatible
    changes may be added without bumping the major version of the extension.
  
*/
class kde_output_management_v2_t : public proxy_t
{
private:
  struct events_t : public detail::events_base_t
  {
  };

  static int dispatcher(uint32_t opcode, const std::vector<detail::any>& args, const std::shared_ptr<detail::events_base_t>& e);

  kde_output_management_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/);

public:
  kde_output_management_v2_t();
  explicit kde_output_management_v2_t(const proxy_t &proxy);
  kde_output_management_v2_t(kde_output_management_v2 *p, wrapper_type t = wrapper_type::standard);

  kde_output_management_v2_t proxy_create_wrapper();

  static const std::string interface_name;

  operator kde_output_management_v2*() const;

  /** \brief provide outputconfiguration object for configuring outputs

      Request an outputconfiguration object through which the client can configure
      output devices.
    
  */
  kde_output_configuration_v2_t create_configuration();

  /** \brief Minimum protocol version required for the \ref create_configuration function
  */
  static constexpr std::uint32_t create_configuration_since_version = 1;

  /** \brief create a list of custom modes

      For details, see the description of kde_mode_list_v2 and
      kde_output_configuration_v2.set_custom_modes.
    
  */
  kde_mode_list_v2_t create_mode_list();

  /** \brief Minimum protocol version required for the \ref create_mode_list function
  */
  static constexpr std::uint32_t create_mode_list_since_version = 1;

};


/** \brief configure single output devices

    outputconfiguration is a client-specific resource that can be used to ask
    the server to apply changes to available output devices.

    The client receives a list of output devices from the registry. When it wants
    to apply new settings, it creates a configuration object from the
    outputmanagement global, writes changes through this object's enable, scale,
    transform and mode calls. It then asks the server to apply these settings in
    an atomic fashion, for example through Linux' DRM interface.

    The server signals back whether the new settings have applied successfully
    or failed to apply. outputdevice objects are updated after the changes have been
    applied to the hardware and before the server side sends the applied event.
  
*/
class kde_output_configuration_v2_t : public proxy_t
{
private:
  struct events_t : public detail::events_base_t
  {
    std::function<void()> applied;
    std::function<void()> failed;
    std::function<void(std::string)> failure_reason;
  };

  static int dispatcher(uint32_t opcode, const std::vector<detail::any>& args, const std::shared_ptr<detail::events_base_t>& e);

  kde_output_configuration_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/);

public:
  kde_output_configuration_v2_t();
  explicit kde_output_configuration_v2_t(const proxy_t &proxy);
  kde_output_configuration_v2_t(kde_output_configuration_v2 *p, wrapper_type t = wrapper_type::standard);

  kde_output_configuration_v2_t proxy_create_wrapper();

  static const std::string interface_name;

  operator kde_output_configuration_v2*() const;

  /** \brief enable or disable an output
      \param outputdevice outputdevice to be en- or disabled
      \param enable 1 to enable or 0 to disable this output

      Mark the output as enabled or disabled.
    
  */
  void enable(kde_output_device_v2_t const& outputdevice, int32_t enable);

  /** \brief Minimum protocol version required for the \ref enable function
  */
  static constexpr std::uint32_t enable_since_version = 1;

  /** \brief switch output-device to mode
      \param outputdevice outputdevice this mode change applies to
      \param mode the mode to apply

      Sets the mode for a given output.
    
  */
  void mode(kde_output_device_v2_t const& outputdevice, kde_output_device_mode_v2_t const& mode);

  /** \brief Minimum protocol version required for the \ref mode function
  */
  static constexpr std::uint32_t mode_since_version = 1;

  /** \brief transform output-device
      \param outputdevice outputdevice this transformation change applies to
      \param transform transform enum

      Sets the transformation for a given output.
    
  */
  void transform(kde_output_device_v2_t const& outputdevice, int32_t transform);

  /** \brief Minimum protocol version required for the \ref transform function
  */
  static constexpr std::uint32_t transform_since_version = 1;

  /** \brief position output in global space
      \param outputdevice outputdevice this position applies to
      \param x position on the x-axis
      \param y position on the y-axis

      Sets the position for this output device. (x,y) describe the top-left corner
      of the output in global space, whereby the origin (0,0) of the global space
      has to be aligned with the top-left corner of the most left and in case this
      does not define a single one the top output.

      There may be no gaps or overlaps between outputs, i.e. the outputs are
      stacked horizontally, vertically, or both on each other.
    
  */
  void position(kde_output_device_v2_t const& outputdevice, int32_t x, int32_t y);

  /** \brief Minimum protocol version required for the \ref position function
  */
  static constexpr std::uint32_t position_since_version = 1;

  /** \brief set scaling factor of this output
      \param outputdevice outputdevice this scale change applies to
      \param scale scaling factor

      Sets the scaling factor for this output device.
    
  */
  void scale(kde_output_device_v2_t const& outputdevice, double scale);

  /** \brief Minimum protocol version required for the \ref scale function
  */
  static constexpr std::uint32_t scale_since_version = 1;

  /** \brief apply configuration changes to all output devices

      Asks the server to apply property changes requested through this outputconfiguration
      object to all outputs on the server side.

      The output configuration can be applied only once. The already_applied protocol error
      will be posted if the apply request is called the second time.
    
  */
  void apply();

  /** \brief Minimum protocol version required for the \ref apply function
  */
  static constexpr std::uint32_t apply_since_version = 1;

  /** \brief set overscan value
      \param outputdevice outputdevice overscan applies to
      \param overscan overscan value

      Set the overscan value of this output device with a value in percent.
    
  */
  void overscan(kde_output_device_v2_t const& outputdevice, uint32_t overscan);

  /** \brief Minimum protocol version required for the \ref overscan function
  */
  static constexpr std::uint32_t overscan_since_version = 1;

  /** \brief set the VRR policy
      \param outputdevice outputdevice this VRR policy applies to
      \param policy the vrr policy to apply

      Set what policy the compositor should employ regarding its use of
      variable refresh rate.
    
  */
  void set_vrr_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_vrr_policy const& policy);

  /** \brief Minimum protocol version required for the \ref set_vrr_policy function
  */
  static constexpr std::uint32_t set_vrr_policy_since_version = 1;

  /** \brief RGB range
      \param outputdevice outputdevice the rgb range applies to
      \param rgb_range 

      Whether full or limited color range should be used
    
  */
  void set_rgb_range(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_rgb_range const& rgb_range);

  /** \brief Minimum protocol version required for the \ref set_rgb_range function
  */
  static constexpr std::uint32_t set_rgb_range_since_version = 1;

  /** \brief Select which primary output to use
      \param output 

  */
  void set_primary_output(kde_output_device_v2_t const& output);

  /** \brief Minimum protocol version required for the \ref set_primary_output function
  */
  static constexpr std::uint32_t set_primary_output_since_version = 2;

  /** \brief Check whether the \ref set_primary_output function is available with
      the currently bound version of the protocol
  */
  bool can_set_primary_output() const;

  /** \brief Set the order of outputs
      \param outputdevice outputdevice the index applies to
      \param priority the priority of the output

      Set the position of the output in the output order list, with lower values
      being earlier in the list. There's no specific value the list has to start
      at, this value is only used in sorting outputs.

      The order of outputs can be used to assign desktop environment components
      to a specific screen, see kde_output_order_v1 and kde-output-device-v2 for
      details. Note that for consistent behavior, the priority value needs to be
      unique among all enabled outputs.
    
  */
  void set_priority(kde_output_device_v2_t const& outputdevice, uint32_t priority);

  /** \brief Minimum protocol version required for the \ref set_priority function
  */
  static constexpr std::uint32_t set_priority_since_version = 3;

  /** \brief Check whether the \ref set_priority function is available with
      the currently bound version of the protocol
  */
  bool can_set_priority() const;

  /** \brief change if HDR should be enabled
      \param outputdevice outputdevice this setting applies to
      \param enable_hdr 1 to enable, 0 to disable hdr

      Sets whether or not the output should be set to HDR mode.
    
  */
  void set_high_dynamic_range(kde_output_device_v2_t const& outputdevice, uint32_t enable_hdr);

  /** \brief Minimum protocol version required for the \ref set_high_dynamic_range function
  */
  static constexpr std::uint32_t set_high_dynamic_range_since_version = 4;

  /** \brief Check whether the \ref set_high_dynamic_range function is available with
      the currently bound version of the protocol
  */
  bool can_set_high_dynamic_range() const;

  /** \brief set the brightness for sdr content
      \param outputdevice outputdevice this setting applies to
      \param sdr_brightness 

      Sets the brightness of standard dynamic range content in nits. Only has an effect while the output is in HDR mode.
      Note that while the value is in nits, that doesn't necessarily translate to the same brightness on the screen.
    
  */
  void set_sdr_brightness(kde_output_device_v2_t const& outputdevice, uint32_t sdr_brightness);

  /** \brief Minimum protocol version required for the \ref set_sdr_brightness function
  */
  static constexpr std::uint32_t set_sdr_brightness_since_version = 4;

  /** \brief Check whether the \ref set_sdr_brightness function is available with
      the currently bound version of the protocol
  */
  bool can_set_sdr_brightness() const;

  /** \brief change if a wide color gamut should be used
      \param outputdevice outputdevice this setting applies to
      \param enable_wcg 1 to enable, 0 to disable wcg

      Whether or not the output should use a wide color gamut
    
  */
  void set_wide_color_gamut(kde_output_device_v2_t const& outputdevice, uint32_t enable_wcg);

  /** \brief Minimum protocol version required for the \ref set_wide_color_gamut function
  */
  static constexpr std::uint32_t set_wide_color_gamut_since_version = 4;

  /** \brief Check whether the \ref set_wide_color_gamut function is available with
      the currently bound version of the protocol
  */
  bool can_set_wide_color_gamut() const;

  /** \brief change when auto rotate should be used
      \param outputdevice outputdevice this setting applies to
      \param policy 

  */
  void set_auto_rotate_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_auto_rotate_policy const& policy);

  /** \brief Minimum protocol version required for the \ref set_auto_rotate_policy function
  */
  static constexpr std::uint32_t set_auto_rotate_policy_since_version = 5;

  /** \brief Check whether the \ref set_auto_rotate_policy function is available with
      the currently bound version of the protocol
  */
  bool can_set_auto_rotate_policy() const;

  /** \brief change the used icc profile for SDR mode
      \param outputdevice outputdevice this setting applies to
      \param profile_path 

  */
  void set_icc_profile_path(kde_output_device_v2_t const& outputdevice, std::string const& profile_path);

  /** \brief Minimum protocol version required for the \ref set_icc_profile_path function
  */
  static constexpr std::uint32_t set_icc_profile_path_since_version = 6;

  /** \brief Check whether the \ref set_icc_profile_path function is available with
      the currently bound version of the protocol
  */
  bool can_set_icc_profile_path() const;

  /** \brief override metadata about the screen's brightness limits
      \param outputdevice outputdevice this setting applies to
      \param max_peak_brightness -1 for not overriding, or positive values in nits
      \param max_frame_average_brightness -1 for not overriding, or positive values in nits
      \param min_brightness -1 for not overriding, or positive values in 0.0001 nits

  */
  void set_brightness_overrides(kde_output_device_v2_t const& outputdevice, int32_t max_peak_brightness, int32_t max_frame_average_brightness, int32_t min_brightness);

  /** \brief Minimum protocol version required for the \ref set_brightness_overrides function
  */
  static constexpr std::uint32_t set_brightness_overrides_since_version = 7;

  /** \brief Check whether the \ref set_brightness_overrides function is available with
      the currently bound version of the protocol
  */
  bool can_set_brightness_overrides() const;

  /** \brief describes which gamut is assumed for sRGB applications
      \param outputdevice outputdevice this setting applies to
      \param gamut_wideness 0 means rec.709 primaries, 10000 means native primaries

      This can be used to provide the colors users assume sRGB applications should have based on the
      default experience on many modern sRGB screens.
    
  */
  void set_sdr_gamut_wideness(kde_output_device_v2_t const& outputdevice, uint32_t gamut_wideness);

  /** \brief Minimum protocol version required for the \ref set_sdr_gamut_wideness function
  */
  static constexpr std::uint32_t set_sdr_gamut_wideness_since_version = 7;

  /** \brief Check whether the \ref set_sdr_gamut_wideness function is available with
      the currently bound version of the protocol
  */
  bool can_set_sdr_gamut_wideness() const;

  /** \brief which source the compositor should use for the color profile on an output in SDR mode
      \param outputdevice outputdevice this setting applies to
      \param color_profile_source the color profile source

  */
  void set_color_profile_source(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_profile_source const& color_profile_source);

  /** \brief Minimum protocol version required for the \ref set_color_profile_source function
  */
  static constexpr std::uint32_t set_color_profile_source_since_version = 8;

  /** \brief Check whether the \ref set_color_profile_source function is available with
      the currently bound version of the protocol
  */
  bool can_set_color_profile_source() const;

  /** \brief brightness multiplier
      \param outputdevice outputdevice this setting applies to
      \param brightness brightness in 0-10000

      Set the brightness modifier of the output. It doesn't specify
      any absolute values, but is merely a multiplier on top of other
      brightness values, like sdr_brightness and brightness_metadata.
      0 is the minimum brightness (not completely dark) and 10000 is
      the maximum brightness.
      This is supported while HDR is active in versions 8 and below,
      or when the device supports the "brightness" capability in
      versions 9 and above.
    
  */
  void set_brightness(kde_output_device_v2_t const& outputdevice, uint32_t brightness);

  /** \brief Minimum protocol version required for the \ref set_brightness function
  */
  static constexpr std::uint32_t set_brightness_since_version = 9;

  /** \brief Check whether the \ref set_brightness function is available with
      the currently bound version of the protocol
  */
  bool can_set_brightness() const;

  /** \brief set the preferred color/power tradeoff
      \param outputdevice outputdevice this setting applies to
      \param preference 

  */
  void set_color_power_tradeoff(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_power_tradeoff const& preference);

  /** \brief Minimum protocol version required for the \ref set_color_power_tradeoff function
  */
  static constexpr std::uint32_t set_color_power_tradeoff_since_version = 10;

  /** \brief Check whether the \ref set_color_power_tradeoff function is available with
      the currently bound version of the protocol
  */
  bool can_set_color_power_tradeoff() const;

  /** \brief dimming multiplier
      \param outputdevice outputdevice this setting applies to
      \param multiplier multiplier in 0-10000

      Set the dimming multiplier of the output. This is similar to the
      brightness setting, except it's meant to be a temporary setting
      only, not persistent and may be implemented differently depending
      on the display.
      0 is the minimum dimming factor (not completely dark) and 10000
      means the output is not dimmed.

      This is supported only when the "brightness" capability is
      also supported.
    
  */
  void set_dimming(kde_output_device_v2_t const& outputdevice, uint32_t multiplier);

  /** \brief Minimum protocol version required for the \ref set_dimming function
  */
  static constexpr std::uint32_t set_dimming_since_version = 11;

  /** \brief Check whether the \ref set_dimming function is available with
      the currently bound version of the protocol
  */
  bool can_set_dimming() const;

  /** \brief source output for mirroring
      \param outputdevice outputdevice this setting applies to
      \param source uuid of the source output

      Set the source output that the outputdevice should mirror its
      viewport from.
    
  */
  void set_replication_source(kde_output_device_v2_t const& outputdevice, std::string const& source);

  /** \brief Minimum protocol version required for the \ref set_replication_source function
  */
  static constexpr std::uint32_t set_replication_source_since_version = 13;

  /** \brief Check whether the \ref set_replication_source function is available with
      the currently bound version of the protocol
  */
  bool can_set_replication_source() const;

  /** \brief if DDC/CI should be used to control brightness etc.
      \param outputdevice outputdevice this setting applies to
      \param allowed 1 if allowed, 0 if disabled

  */
  void set_ddc_ci_allowed(kde_output_device_v2_t const& outputdevice, uint32_t allowed);

  /** \brief Minimum protocol version required for the \ref set_ddc_ci_allowed function
  */
  static constexpr std::uint32_t set_ddc_ci_allowed_since_version = 14;

  /** \brief Check whether the \ref set_ddc_ci_allowed function is available with
      the currently bound version of the protocol
  */
  bool can_set_ddc_ci_allowed() const;

  /** \brief override the max bpc
      \param outputdevice outputdevice this setting applies to
      \param max_bpc 0 for the default / automatic

      This limits the amount of bits per color that are sent to the display.
    
  */
  void set_max_bits_per_color(kde_output_device_v2_t const& outputdevice, uint32_t max_bpc);

  /** \brief Minimum protocol version required for the \ref set_max_bits_per_color function
  */
  static constexpr std::uint32_t set_max_bits_per_color_since_version = 15;

  /** \brief Check whether the \ref set_max_bits_per_color function is available with
      the currently bound version of the protocol
  */
  bool can_set_max_bits_per_color() const;

  /** \brief set when the compositor may apply EDR
      \param outputdevice outputdevice this setting applies to
      \param policy 

      When EDR is enabled, the compositor may increase the backlight beyond
      the user-specified setting, in order to present HDR content on displays
      without native HDR support.
      This will usually result in better visuals, but also increases battery
      usage.
    
  */
  void set_edr_policy(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_edr_policy const& policy);

  /** \brief Minimum protocol version required for the \ref set_edr_policy function
  */
  static constexpr std::uint32_t set_edr_policy_since_version = 16;

  /** \brief Check whether the \ref set_edr_policy function is available with
      the currently bound version of the protocol
  */
  bool can_set_edr_policy() const;

  /** \brief sharpness strength
      \param outputdevice outputdevice this setting applies to
      \param sharpness sharpness in 0-10000

        This is the sharpness modifier of the output.
        0 is sharpness disabled and 10000 is the maximum sharpness
    
  */
  void set_sharpness(kde_output_device_v2_t const& outputdevice, uint32_t sharpness);

  /** \brief Minimum protocol version required for the \ref set_sharpness function
  */
  static constexpr std::uint32_t set_sharpness_since_version = 17;

  /** \brief Check whether the \ref set_sharpness function is available with
      the currently bound version of the protocol
  */
  bool can_set_sharpness() const;

  /** \brief set the custom mode list
      \param outputdevice outputdevice this setting applies to
      \param modes 

      Set the list of custom modes for this output. The compositor
      will in response generate the requested modes and add them to
      the output (or delete ones no longer in the list).
      This can be useful for overclocking displays, or for working
      around broken EDIDs.
      Note that there is no guarantee for any custom mode to
      actually work, or even to leave the display undamaged (in the
      case of CRTs). It's entirely the responsibility of the user
      to ensure each added mode is the right one for their display.
    
  */
  void set_custom_modes(kde_output_device_v2_t const& outputdevice, kde_mode_list_v2_t const& modes);

  /** \brief Minimum protocol version required for the \ref set_custom_modes function
  */
  static constexpr std::uint32_t set_custom_modes_since_version = 18;

  /** \brief Check whether the \ref set_custom_modes function is available with
      the currently bound version of the protocol
  */
  bool can_set_custom_modes() const;

  /** \brief whether or not automatic brightness is enabled
      \param outputdevice outputdevice this setting applies to
      \param enabled 1 for enabled, 0 for disabled

  */
  void set_auto_brightness(kde_output_device_v2_t const& outputdevice, uint32_t enabled);

  /** \brief Minimum protocol version required for the \ref set_auto_brightness function
  */
  static constexpr std::uint32_t set_auto_brightness_since_version = 19;

  /** \brief Check whether the \ref set_auto_brightness function is available with
      the currently bound version of the protocol
  */
  bool can_set_auto_brightness() const;

  /** \brief change the used icc profile for HDR mode
      \param outputdevice outputdevice this setting applies to
      \param profile_path 

  */
  void set_hdr_icc_profile_path(kde_output_device_v2_t const& outputdevice, std::string const& profile_path);

  /** \brief Minimum protocol version required for the \ref set_hdr_icc_profile_path function
  */
  static constexpr std::uint32_t set_hdr_icc_profile_path_since_version = 20;

  /** \brief Check whether the \ref set_hdr_icc_profile_path function is available with
      the currently bound version of the protocol
  */
  bool can_set_hdr_icc_profile_path() const;

  /** \brief which source the compositor should use for the color profile on an output in HDR mode
      \param outputdevice outputdevice this setting applies to
      \param color_profile_source the color profile source

  */
  void set_hdr_color_profile_source(kde_output_device_v2_t const& outputdevice, kde_output_configuration_v2_color_profile_source const& color_profile_source);

  /** \brief Minimum protocol version required for the \ref set_hdr_color_profile_source function
  */
  static constexpr std::uint32_t set_hdr_color_profile_source_since_version = 20;

  /** \brief Check whether the \ref set_hdr_color_profile_source function is available with
      the currently bound version of the protocol
  */
  bool can_set_hdr_color_profile_source() const;

  /** \brief set the allowed level of adaptive backlight modulation
      \param outputdevice outputdevice this setting applies to
      \param level 0 is off, 4 is the maximum level

      Adaptive backlight modulation is a feature that reduces the backlight
      and increases contrast of colors on the screen to improve power usage.
    
  */
  void set_abm_level(kde_output_device_v2_t const& outputdevice, uint32_t level);

  /** \brief Minimum protocol version required for the \ref set_abm_level function
  */
  static constexpr std::uint32_t set_abm_level_since_version = 21;

  /** \brief Check whether the \ref set_abm_level function is available with
      the currently bound version of the protocol
  */
  bool can_set_abm_level() const;

  /** \brief configuration changes have been applied

      Sent after the server has successfully applied the changes.
      .
    
  */
  std::function<void()> &on_applied();

  /** \brief configuration changes failed to apply

      Sent if the server rejects the changes or failed to apply them.
    
  */
  std::function<void()> &on_failed();

  /** \brief reason for failure
      \param reason reason for failure

      Describes why applying the output configuration failed. Is only
      sent before the failure event.
    
  */
  std::function<void(std::string)> &on_failure_reason();

};

/** \brief kde_output_configuration_v2 error values

      These error can be emitted in response to kde_output_configuration_v2 requests.
    
  */
enum class kde_output_configuration_v2_error : uint32_t
  {
  /** \brief the config is already applied */
  already_applied = 0
};

/** \brief describes vrr policy

      Describes when the compositor may employ variable refresh rate
    
  */
enum class kde_output_configuration_v2_vrr_policy : uint32_t
  {
  never = 0,
  always = 1,
  automatic = 2
};

/** \brief describes RGB range policy

      Whether this output should use full or limited rgb.
    
  */
enum class kde_output_configuration_v2_rgb_range : uint32_t
  {
  automatic = 0,
  full = 1,
  limited = 2
};

/** \brief describes when auto rotate should be used

  */
enum class kde_output_configuration_v2_auto_rotate_policy : uint32_t
  {
  never = 0,
  in_tablet_mode = 1,
  always = 2
};

/** \brief which source the compositor should use for the color profile on an output

  */
enum class kde_output_configuration_v2_color_profile_source : uint32_t
  {
  sRGB = 0,
  ICC = 1,
  EDID = 2
};

/** \brief tradeoff between power and accuracy

      The compositor can do a lot of things that trade between
      performance, power and color accuracy. This setting describes
      a high level preference from the user about in which direction
      that tradeoff should be made.
    
  */
enum class kde_output_configuration_v2_color_power_tradeoff : uint32_t
  {
  /** \brief prefer efficiency and performance */
  efficiency = 0,
  /** \brief prefer accuracy */
  accuracy = 1
};

/** \brief when the compositor may make use of EDR

  */
enum class kde_output_configuration_v2_edr_policy : uint32_t
  {
  never = 0,
  always = 1
};


/** \brief a list of custom modes

    This list is populated by first setting each relevant property,
    and then calling add_mode to add a mode with these properties.
    One would for example call
    - set_resolution
    - set_refresh_rate
    - set_reduced_blanking
    - add_mode

    add_mode does not reset the properties that were previously set,
    they are valid until the object is destroyed.
    The compositor may additionally have sensible defaults for some
    properties like reduced_blanking, but for consistent results,
    it's best to always set each known property every time.

    One can also specify custom modes with CVT timings, for example
    - add_cvt
    - add_cvt

    The parameters resolution and refresh rate are required, if they
    are not set, the missing_parameters error will be emitted.
  
*/
class kde_mode_list_v2_t : public proxy_t
{
private:
  struct events_t : public detail::events_base_t
  {
  };

  static int dispatcher(uint32_t opcode, const std::vector<detail::any>& args, const std::shared_ptr<detail::events_base_t>& e);

  kde_mode_list_v2_t(proxy_t const &wrapped_proxy, construct_proxy_wrapper_tag /*unused*/);

public:
  kde_mode_list_v2_t();
  explicit kde_mode_list_v2_t(const proxy_t &proxy);
  kde_mode_list_v2_t(kde_mode_list_v2 *p, wrapper_type t = wrapper_type::standard);

  kde_mode_list_v2_t proxy_create_wrapper();

  static const std::string interface_name;

  operator kde_mode_list_v2*() const;

  /** \brief Add the current mode configuration to the list

  */
  void add_mode();

  /** \brief Minimum protocol version required for the \ref add_mode function
  */
  static constexpr std::uint32_t add_mode_since_version = 1;

  /** \brief 
      \param width 
      \param height 

  */
  void set_resolution(uint32_t width, uint32_t height);

  /** \brief Minimum protocol version required for the \ref set_resolution function
  */
  static constexpr std::uint32_t set_resolution_since_version = 1;

  /** \brief 
      \param rate in milliHz

  */
  void set_refresh_rate(uint32_t rate);

  /** \brief Minimum protocol version required for the \ref set_refresh_rate function
  */
  static constexpr std::uint32_t set_refresh_rate_since_version = 1;

  /** \brief whether or not the mode should have reduced blanking
      \param reduced 1 for reduced blanking, 0 for normal vblank duration

      Reduced blanking is an optimization that can reduce bandwidth / timing
      requirements for a display mode by reducing the time vblank takes.
      As not all displays support it, it may be desired to still turn it off
      though (like with CRTs, where full blanking is required).
    
  */
  void set_reduced_blanking(uint32_t reduced);

  /** \brief Minimum protocol version required for the \ref set_reduced_blanking function
  */
  static constexpr std::uint32_t set_reduced_blanking_since_version = 1;

  /** \brief new mode with CVT timings
      \param dot_clock pixel clock in kHz
      \param hdisplay horizontal display size
      \param hsync_start horizontal sync start
      \param hsync_end horizontal sync end
      \param htotal horizontal total size
      \param hskew horizontal skew
      \param vdisplay vertical display size
      \param vsync_start vertical sync start
      \param vsync_end vertical sync end
      \param vtotal vertical total size
      \param vscan vertical scan
      \param flags flags, see DRM_MODE_FLAG_*

      Adds a new mode with the specified CVT timings.
    
  */
  void add_cvt(uint32_t dot_clock, uint32_t hdisplay, uint32_t hsync_start, uint32_t hsync_end, uint32_t htotal, uint32_t hskew, uint32_t vdisplay, uint32_t vsync_start, uint32_t vsync_end, uint32_t vtotal, uint32_t vscan, uint32_t flags);

  /** \brief Minimum protocol version required for the \ref add_cvt function
  */
  static constexpr std::uint32_t add_cvt_since_version = 22;

  /** \brief Check whether the \ref add_cvt function is available with
      the currently bound version of the protocol
  */
  bool can_add_cvt() const;

};

/** \brief kde_mode_list_v2 error values

      These errors can be emitted in response to add_mode requests.
    
  */
enum class kde_mode_list_v2_error : uint32_t
  {
  /** \brief a required parameter wasn't set */
  missing_parameters = 0
};



}
