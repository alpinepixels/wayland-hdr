/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DirtyRegionTracker.h"
#include "GUIProcessingObservation.h"
#include "GUIWindow.h"
#include "IMsgTargetCallback.h"
#include "IWindowManagerCallback.h"
#include "guilib/WindowIDs.h"
#include "messaging/IMessageTarget.h"

#include <atomic>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

class CGUIDialog;
class CGUIDialogBusy;
class CGUIMediaWindow;

#ifdef TARGET_WINDOWS_STORE
#pragma pack(push, 8)
#endif
enum class DialogModalityType;
#ifdef TARGET_WINDOWS_STORE
#pragma pack(pop)
#endif

namespace KODI
{
  namespace MESSAGING
  {
    class CApplicationMessenger;
  }
}

#define WINDOW_ID_MASK 0xffff

/*!
 \ingroup winman
 \brief
 */
class CGUIWindowManager : public KODI::MESSAGING::IMessageTarget
{
  friend CGUIDialog;
  friend CGUIDialogBusy;
  friend CGUIMediaWindow;
  friend CGUIWindow;

public:
  CGUIWindowManager();
  ~CGUIWindowManager() override;
  bool SendMessage(CGUIMessage& message);
  bool SendMessage(int message, int senderID, int destID, int param1 = 0, int param2 = 0);
  bool SendMessage(CGUIMessage& message, int window);
  void Initialize();
  bool Add(CGUIWindow* pWindow);
  void AddUniqueInstance(CGUIWindow *window);
  void AddCustomWindow(CGUIWindow* pWindow);
  void Remove(int id);
  void Delete(int id);
  void ActivateWindow(int iWindowID, const std::string &strPath = "");
  void ForceActivateWindow(int iWindowID, const std::string &strPath = "");
  void ChangeActiveWindow(int iNewID, const std::string &strPath = "");
  void ActivateWindow(int iWindowID, const std::vector<std::string>& params, bool swappingWindows = false, bool force = false);
  void PreviousWindow();

  /**
   * \brief Switch window to fullscreen
   *
   * \param force enforce fullscreen switch
   * \return True if switch is made to fullscreen, otherwise False
   */
  bool SwitchToFullScreen(bool force = false);

  void CloseDialogs(bool forceClose = false) const;
  void CloseInternalModalDialogs(bool forceClose = false) const;

  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg) override;
  int GetMessageMask() override;

  // OnAction() runs through our active dialogs and windows and sends the message
  // off to the callbacks (application, python, playlist player) and to the
  // currently focused window(s).  Returns true only if the message is handled.
  bool OnAction(const CAction &action) const;

  /*! \brief Process active controls allowing them to animate before rendering.
   */
  //! Returns partial positive scheduling observations, never idle-sleep authority.
  KODI::GUILIB::GUIProcessingObservation Process(unsigned int currentTime);

  /*! \brief Mark the screen as dirty, forcing a redraw at the next Render()
   */
  void MarkDirty();

  // Owner-thread publication demand: reconstruct the target without invalidating
  // already processed controls when the native backend redraws the whole target.
  // Other backends retain their existing dirty-region contract.
  void RequestGuiPublication();
  bool HasPendingGuiPublication() const { return m_guiPublicationRequested; }

  /*! \brief Mark a region as dirty, forcing a redraw at the next Render()
   */
  void MarkDirty(const CRect& rect);

  /*! \brief True if Process() collected any dirty regions this frame.
   *   Callable after Process() to decide whether the render pass needs
   *   to run; used by the dirty-driven skip in CApplication::FrameMove
   *   (currently gated to D2P plane and HDR GUI compositing FBO contexts).
   */
  //! True when this pass's Process reported dirty regions, or when an explicit invalidation
  //! (MarkDirty) has not yet been consumed by Render. Removing content (a dialog closing, a window
  //! with nothing to draw replacing another) is reported only through MarkDirty, so callers that
  //! skip clean GUI frames must see it too.
  // Owner-thread-only retained OSD scheduling. The dirty latch
  // survives multiple Process calls while the backend declines admission.
  static bool IsRetainedVideoOsdEnabled();
  //! allowCompanionsOnly additionally accepts the processed, settled seek bar / Estuary top
  //! bar companions without an OSD (the paused presentation). Existing callers pass false.
  bool HasStableVideoOsd(bool allowEmpty = false, bool allowCompanionsOnly = false) const;
  //! Admission for rendering the fullscreen-video GUI offscreen into the video producer's GUI
  //! pool. Unlike retention, publication redraws the current content, so dialogs that are
  //! opening or closing, unqualified companions and a moving pointer are ordinary content here.
  //! Window transitions and nested loops keep the compatibility path.
  bool CanPublishVideoOsdOffscreen() const;
  //! GUI-side admission only. A completed composition still requires backend
  //! publication and native submission evidence; reuse also requires quiet GUI work.
  bool CanObserveRetainedVideoComposition(bool requireQuietGui) const;
  //! Current clean fullscreen lifecycle gate for bounded processing deferral.
  //! Publication demand and render history are not control-processing obligations.
  //! When Process Info is required, an empty dialog set cannot qualify.
  bool CanDeferFullscreenVideoProcessing(bool requireProcessInfo = false) const;
  //! Owner-thread eligibility for retaining a settled, qualified GUI-only publication.
  //! Does not establish backend publication or presentation authority.
  bool CanRetainGuiOnlyWindow() const;
  //! Candidate traversal capability, not a certificate of information completeness.
  //! Called on the GUI owner; the current traversal must still prove its dependencies.
  bool CanObserveCompleteInformationDependencies(int windowId) const;
  //! Qualified ordinary window with actual offscreen reconstruction demand.
  bool HasQualifiedGuiOnlyPublicationWork() const;
  bool HasUnrenderedGuiChanges() const;
  bool HasDirtyRegions() const
  {
    return !m_dirtyregions.empty() || HasPendingInvalidation();
  }

  //! True when something changed the GUI on purpose since the last Render: an explicit
  //! invalidation (MarkDirty) or input handled by OnAction. Unlike HasDirtyRegions this excludes
  //! changes Process finds on its own each pass (labels and progress following the player clock),
  //! which a renderer that draws once per frame time can leave for the next frame time.
  bool HasPendingInvalidation() const
  {
    return m_pendingInvalidation.load(std::memory_order_acquire);
  }

  /*! \brief Rendering of the current window and any dialogs
   Render is called every frame to draw the current window and any dialogs.
   It should only be called from the application thread.
   Returns true only if it has rendered something.
   */
  bool Render();

  void RenderEx() const;

  /*! \brief Do any post render activities.
   */
  void AfterRender();

  /*! \brief Per-frame updating of the current window and any dialogs
   FrameMove is called every frame to update the current window and any dialogs
   on screen. It should only be called from the application thread.
   */
  void FrameMove();

  //! Service lifecycle work independently of a retained fullscreen processing observation.
  //! Only the ordinary notification-driven owner may supply a retained observation.
  void ServiceOwnerFrameMove(bool retainedProcessing);

  /*! \brief Return whether the window manager is initialized.
   The window manager is initialized on skin load - if the skin isn't yet loaded,
   no windows should be able to be initialized.
   \return true if the window manager is initialized, false otherwise.
   */
  bool Initialized() const { return m_initialized; }

  /*! \brief Return whether a nested render loop is currently running.
   A modal dialog pumps the application from its own Open() loop, leaving the GUI
   message handlers below it suspended while still holding pointers into the control
   tree. Destroying windows or controls has to wait until the stack has unwound.
   \return true if called from within a nested render loop, false otherwise.
   */
  bool IsNested() const { return m_iNested > 0; }

  /*! \brief Create and initialize all windows and dialogs
   */
  void CreateWindows();

  /*! \brief Destroy and remove all windows and dialogs
  *
  * \return true on success, false if destruction fails for any window
  */
  bool DestroyWindows();

  /*! \brief Destroy and remove the window or dialog with the given id
   *
   *\param id the window id
   */
  void DestroyWindow(int id);

  /*! \brief Return the window of type \code{T} with the given id or
   * null if no window exists with the given id.
   *
   * \tparam T the window class type
   * \param id the window id
   * \return the window with for the given type \code{T} or null
   */
  template<typename T,
           typename std::enable_if<std::is_base_of<CGUIWindow, T>::value>::type* = nullptr>
  T* GetWindow(int id) const
  {
    return dynamic_cast<T*>(GetWindow(id));
  }

  /*! \brief Return the window with the given id or null.
   *
   * \param id the window id
   * \return the window with the given id or null
   */
  CGUIWindow* GetWindow(int id) const;

  // The unfiltered information lookup route, provided all routing producers
  // are covered by window lifecycle notifications. Null means unqualified.
  CGUIWindow* GetWindowForInformationObservation(int contextWindow) const;

  // Retain a registered window across a reentrant application-thread callback.
  std::shared_ptr<CGUIWindow> GetWindowShared(int id) const;
  bool IsWindowRegistered(const std::shared_ptr<CGUIWindow>& window) const;

  // Non-owning registration identity; never extends native window lifetime.
  std::weak_ptr<CGUIWindow> GetWindowIdentity(int id) const;

  // Nonblocking property read, validated against the original registration.
  // False means the caller must use the existing synchronized path.
  bool TryGetRegisteredWindowProperty(int id,
                                      const std::weak_ptr<CGUIWindow>& identity,
                                      const std::string& key,
                                      CVariant& value) const;

  // Same registration and nonblocking lock contract as the read. True also
  // includes unchanged values; notifications are emitted only for mutations.
  bool TrySetRegisteredWindowProperty(int id,
                                      const std::weak_ptr<CGUIWindow>& identity,
                                      const std::string& key,
                                      const CVariant& value);
  bool TryClearRegisteredWindowProperties(int id, const std::weak_ptr<CGUIWindow>& identity);

  /*! \brief Return the dialog window with the given id or null.
   *
   * \param id the dialog window id
   * \return the dialog window with the given id or null
   */
  CGUIDialog* GetDialog(int id) const;

  void SetCallback(IWindowManagerCallback& callback);
  void DeInitialize();

  /*! \brief Register a dialog as active dialog
   *
   * \param dialog The dialog to register as active dialog
   */
  void RegisterDialog(CGUIWindow* dialog);
  void RemoveDialog(int id);

  /*! \brief Get the ID of the topmost dialog
   *
   * \param ignoreClosing ignore dialog is closing
   * \return the ID of the topmost dialog or WINDOW_INVALID if no dialog is active
   */
  int GetTopmostDialog(bool ignoreClosing = false) const;

  /*! \brief Get the ID of the topmost modal dialog
   *
   * \param ignoreClosing ignore dialog is closing
   * \return the ID of the topmost modal dialog or WINDOW_INVALID if no modal dialog is active
   */
  int GetTopmostModalDialog(bool ignoreClosing = false) const;

  void SendThreadMessage(const CGUIMessage& message, int window = 0);
  void DispatchThreadMessages();
  // method to removed queued messages with message id in the requested message id list.
  // pMessageIDList: point to first integer of a 0 ends integer array.
  int RemoveThreadMessageByMessageIds(const int* pMessageIDList);
  // Message targets remain externally owned. RemoveMsgTarget revokes every
  // registration for the pointer and waits for callbacks on other threads to
  // finish. If called reentrantly by that target, its current callback may
  // finish after removal returns; the owner must keep the object alive until
  // that callback unwinds. Registry locks are never held over callbacks.
  void AddMsgTarget( IMsgTargetCallback* pMsgTarget );
  void RemoveMsgTarget(IMsgTargetCallback* pMsgTarget);
  int GetActiveWindow() const;
  int GetActiveWindowOrDialog() const;
  bool HasModalDialog(bool ignoreClosing) const;
  bool HasVisibleModalDialog() const;
  bool IsDialogTopmost(int id, bool modal = false) const;
  bool IsDialogTopmost(const std::string &xmlFile, bool modal = false) const;
  bool IsModalDialogTopmost(int id) const;
  bool IsModalDialogTopmost(const std::string &xmlFile) const;
  bool IsWindowActive(int id, bool ignoreClosing = true,
                      bool* notificationQualified = nullptr) const;
  bool IsWindowVisible(int id) const;
  // Context-independent numeric observations, published by the window owner.
  bool ObserveWindowVisible(int id) const;
  std::optional<bool> ObserveActiveModalDialog() const;
  bool IsWindowActive(const std::string &xmlFile, bool ignoreClosing = true,
                      bool* notificationQualified = nullptr) const;
  bool IsWindowVisible(const std::string &xmlFile) const;
  /*! \brief Checks if the given window is an addon window.
   *
   * \return true if the given window is an addon window, otherwise false.
   */
  bool IsAddonWindow(int id) const { return (id >= WINDOW_ADDON_START && id <= WINDOW_ADDON_END); }
  /*! \brief Checks if the given window is a python window.
   *
   * \return true if the given window is a python window, otherwise false.
   */
  bool IsPythonWindow(int id) const
  {
    return (id >= WINDOW_PYTHON_START && id <= WINDOW_PYTHON_END);
  }

  bool HasVisibleControls();

#ifdef _DEBUG
  void DumpTextureUse();
#endif
private:
  template<typename Mutation>
  bool TryMutateRegisteredWindowProperties(int id,
                                           const std::weak_ptr<CGUIWindow>& identity,
                                           Mutation mutation);
  bool CanUseGuiOnlyWindow(bool requirePublicationWork) const;
  bool HasQualifiedVideoDialogs(bool forProcessing,
                                bool allowPointerOnly,
                                bool allowCompanionsOnly = false) const;
  bool CanDeferRenderDepth(const CGUIWindow* window) const;
  void AssignRenderDepth(CGUIWindow* window);
  void RenderPass() const;
  /*! \brief Render in one back to front pass.
   */
  void RenderPassSingle() const;
  /*! \brief Render opaque elements front to back, and transparent ones back to front
   */
  void RenderPassDual() const;

  void LoadNotOnDemandWindows();
  void UnloadNotOnDemandWindows();
  void AddToWindowHistory(int newWindowID);
  // Caller holds the graphics context. Lifetime retention is separate from
  // the exact active-dialog registration authority checked here.
  bool IsDialogRegistrationCurrent(
      const std::shared_ptr<CGUIWindow>& dialog,
      const std::shared_ptr<const std::uint8_t>& identity) const;

  /*!
   \brief Check if the given window id is in the window history, and if so, remove this
    window and all overlying windows from the history so that we always have a predictable
    "Back" behaviour for each window.

   \param windowID the window id to remove from the window history
   */
  void RemoveFromWindowHistory(int windowID);
  void ClearWindowHistory();
  [[nodiscard]] bool BeginWindowClose(CGUIWindow* window, int nextWindowID = 0);
  void PreviousWindow_Internal();
  void AdvancePendingWindowTransitions();
  void DeferActivation(int windowID, const std::vector<std::string>& params,
                       bool swappingWindows, bool force, int closingWindowID,
                       const std::shared_ptr<CGUIWindow>& destination);
  void DeferPreviousWindow(int closingWindowID, int expectedHistoryWindowID,
                           const std::shared_ptr<CGUIWindow>& destination);
  int GetTopmostDialog(bool modal, bool ignoreClosing) const;

  friend class KODI::MESSAGING::CApplicationMessenger;

  /*! \brief Activate the given window.
   *
   * \param windowID The window ID to activate.
   * \param params Parameter
   * \param swappingWindows True if the window should be swapped with the previous window instead of put it in the window history, otherwise false
   * \param force True to ignore checks which refuses opening the window, otherwise false
   */
  void ActivateWindow_Internal(int windowID, const std::vector<std::string> &params, bool swappingWindows, bool force = false);
  bool ProcessRenderLoop(bool renderOnly);

  struct PendingWindowTransition
  {
    enum class Kind
    {
      ACTIVATE,
      PREVIOUS,
    };
    Kind kind{Kind::ACTIVATE};
    int windowID{WINDOW_INVALID};
    std::vector<std::string> params;
    bool swappingWindows{};
    bool force{};
    int closingWindowID{WINDOW_INVALID};
    int expectedHistoryWindowID{WINDOW_INVALID};
    std::weak_ptr<CGUIWindow> destinationIdentity;
  };
  std::deque<PendingWindowTransition> m_pendingWindowTransitions;
  bool m_waitingForWindowClose{};
  bool m_dispatchingWindowTransition{};

  bool HandleAction(const CAction &action) const;

  // Registry mutation also holds the graphics lock. The narrow lock is
  // never held across callbacks, window destruction or graphics lock acquisition.
  mutable std::mutex m_windowRegistryMutex;
  std::unordered_map<int, std::shared_ptr<CGUIWindow>> m_mapWindows;

  // Immutable processing snapshot, invalidated under the graphics
  // context lock whenever the registered window map changes.
  using WindowProcessingSnapshot =
      std::vector<std::shared_ptr<CGUIWindow>>;
  std::shared_ptr<const WindowProcessingSnapshot> m_processWindowSnapshot;
  std::vector<std::shared_ptr<CGUIWindow>> m_vecCustomWindows;
  std::vector<std::shared_ptr<CGUIWindow>> m_activeDialogs;
  std::vector<std::shared_ptr<CGUIWindow>> m_deleteWindows;

  std::deque<int> m_windowHistory;

  struct WindowConditionState
  {
    int activeWindow{WINDOW_INVALID};
    std::vector<int> visibleDialogs;
    std::optional<bool> activeModal{false};
  };
  // Publication contains values only, never window ownership. Writers are
  // serialized by the existing graphics context; readers take neither that
  // lock nor the application frame-move guard.
  std::atomic<std::shared_ptr<const WindowConditionState>> m_windowConditionState{
      std::make_shared<const WindowConditionState>()};
  void PublishWindowConditionState();

  IWindowManagerCallback* m_pCallback;
  std::list< std::pair<CGUIMessage*,int> > m_vecThreadMessages;
  CCriticalSection m_critSection;
  struct MsgTargetRegistration;
  void RetireAllMsgTargets();
  mutable std::mutex m_msgTargetMutex;
  std::vector<std::shared_ptr<MsgTargetRegistration>> m_vecMsgTargets;

  int  m_iNested;
  bool m_initialized;
  mutable bool m_touchGestureActive{false};
  mutable bool m_inhibitTouchGestureEvents{false};

  // Owner-thread state: the last Process pass deferred depth preparation.
  // A render-only pass must also prepare fresh depth when this is set.
  bool m_renderDepthDeferred{false};
  // Separate from control dirtiness. Survives processing and refused admission.
  // Consumed by Render; the backend owns completion and failed-publication retry.
  bool m_guiPublicationRequested{false};
  CDirtyRegionList m_dirtyregions;
  std::atomic_bool m_unrenderedGuiChanges{true};
  CDirtyRegionTracker m_tracker;
  //! Set by MarkDirty and by input reaching OnAction, cleared when Render consumes the tracker.
  //! Mutable because OnAction is const.
  mutable std::atomic<bool> m_pendingInvalidation{false};
};
