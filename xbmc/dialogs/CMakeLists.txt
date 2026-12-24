set(SOURCES GUIDialogBoxBase.cpp
            GUIDialogBusy.cpp
            GUIDialogBusyNoCancel.cpp
            GUIDialogButtonMenu.cpp
            GUIDialogCache.cpp
            GUIDialogColorPicker.cpp
            GUIDialogContextMenu.cpp
            GUIDialogExtendedProgressBar.cpp
            GUIDialogFileBrowser.cpp
            GUIDialogGamepad.cpp
            GUIDialogKaiToast.cpp
            GUIDialogKeyboardGeneric.cpp
            GUIDialogKeyboardTouch.cpp
            GUIDialogMediaFilter.cpp
            GUIDialogMediaSource.cpp
            GUIDialogNumeric.cpp
            GUIDialogOK.cpp
            GUIDialogPlayerControls.cpp
            GUIDialogHadesPlayerInfo.cpp
            GUIDialogHadesProjector.cpp
            GUIDialogPlayerProcessInfo.cpp
            GUIDialogProgress.cpp
            GUIDialogSeekBar.cpp
            GUIDialogSelect.cpp
            GUIDialogSimpleMenu.cpp
            GUIDialogSlider.cpp
            GUIDialogSmartPlaylistEditor.cpp
            GUIDialogSmartPlaylistRule.cpp
            GUIDialogSubMenu.cpp
            GUIDialogTextViewer.cpp
            GUIDialogVolumeBar.cpp
            GUIDialogYesNo.cpp)

set(HEADERS GUIDialogBoxBase.h
            GUIDialogBusy.h
            GUIDialogBusyNoCancel.h
            GUIDialogButtonMenu.h
            GUIDialogCache.h
            GUIDialogColorPicker.h
            GUIDialogContextMenu.h
            GUIDialogExtendedProgressBar.h
            GUIDialogFileBrowser.h
            GUIDialogGamepad.h
            GUIDialogKaiToast.h
            GUIDialogKeyboardGeneric.h
            GUIDialogKeyboardTouch.h
            GUIDialogMediaFilter.h
            GUIDialogMediaSource.h
            GUIDialogNumeric.h
            GUIDialogOK.h
            GUIDialogPlayerControls.h
            GUIDialogHadesPlayerInfo.h
            GUIDialogHadesProjector.h
            GUIDialogPlayerProcessInfo.h
            PlayerInfoRefresh.h
            GUIDialogProgress.h
            GUIDialogSeekBar.h
            GUIDialogSelect.h
            GUIDialogSimpleMenu.h
            GUIDialogSlider.h
            GUIDialogSmartPlaylistEditor.h
            GUIDialogSmartPlaylistRule.h
            GUIDialogSubMenu.h
            GUIDialogTextViewer.h
            GUIDialogVolumeBar.h
            GUIDialogYesNo.h
            IGUIVolumeBarCallback.h)

if(ENABLE_OPTICAL)
  list(APPEND SOURCES GUIDialogPlayEject.cpp)
  list(APPEND HEADERS GUIDialogPlayEject.h)
endif()

# Hades: the video analyser, with the DV bridge (its measures: cores/VideoPlayer/VideoRenderers)
if(ENABLE_DVBRIDGE)
  list(APPEND SOURCES GUIDialogHadesBadges.cpp
                      GUIDialogHadesCompare.cpp
                      GUIDialogHadesMeter.cpp
                      GUIDialogHadesMiniInfo.cpp
                      GUIDialogHadesOverlay.cpp
                      GUIDialogHadesPhone.cpp
                      GUIDialogHadesPicture.cpp
                      GUIDialogHadesScopes.cpp
                      HadesPanelActions.cpp)
  list(APPEND HEADERS GUIDialogHadesBadges.h
                      GUIDialogHadesCompare.h
                      GUIDialogHadesMeter.h
                      GUIDialogHadesMiniInfo.h
                      GUIDialogHadesOverlay.h
                      GUIDialogHadesPhone.h
                      GUIDialogHadesPicture.h
                      GUIDialogHadesScopes.h
                      HadesPanelActions.h)
endif()

core_add_library(dialogs)
if(ENABLE_DVBRIDGE)
  # Hades: the picture by hand (windowing/gbm/PictureByHandKodi.h)
  target_link_libraries(${CORE_LIBRARY} PRIVATE dvbridge_core)
endif()
