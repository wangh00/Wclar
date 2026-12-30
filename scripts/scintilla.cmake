# Scintilla 5.7.0 is hash-pinned in CMakeLists.txt. Generate private copies so
# configuring Wclar never modifies the dependency shared by other builds.
set(core "${scintilla_SOURCE_DIR}/src")
set(win "${scintilla_SOURCE_DIR}/win32")
set(output "${CMAKE_CURRENT_BINARY_DIR}/diff-editor")
file(GLOB sources "${core}/*.cxx" "${win}/*.cxx")
list(REMOVE_ITEM sources "${win}/ScintillaDLL.cxx" "${core}/AutoComplete.cxx" "${core}/CallTip.cxx"
    "${win}/ListBox.cxx" "${win}/PlatWin.cxx"
    "${core}/Indicator.cxx" "${core}/LineMarker.cxx" "${core}/CellBuffer.cxx" "${core}/EditModel.cxx"
    "${core}/ScintillaBase.cxx" "${win}/ScintillaWin.cxx" "${core}/Editor.cxx")

function(omit first after)
    string(FIND "${code}" "${first}" start)
    string(FIND "${code}" "${after}" end)
    if(start LESS 0 OR end LESS_EQUAL start)
        message(FATAL_ERROR "Scintilla source changed at ${first}. Review the diff editor configuration.")
    endif()
    string(SUBSTRING "${code}" 0 ${start} prefix)
    string(SUBSTRING "${code}" ${end} -1 suffix)
    set(code "${prefix}${suffix}" PARENT_SCOPE)
endfunction()

# Keep the native context menu and IME. Plain text uses Editor's own input,
# keyboard, style notification and message handlers.
file(READ "${core}/ScintillaBase.h" code)
string(REPLACE "public Editor, IListBoxDelegate" "public Editor" code "${code}")
omit("Scintilla::Internal::AutoComplete ac" "ScintillaBase();")
omit("void InsertCharacter(" "void Command(")
omit("int KeyCommand(" "void MoveImeCarets(")
omit("void AutoCompleteInsert(" "virtual void AddToPopUp(")
omit("void NotifyStyleToNeeded(" "public:\n\t// Deleted")
omit("// Public so scintilla_send_message" "\n};\n\n}")
file(CONFIGURE OUTPUT "${output}/ScintillaBase.h" CONTENT "${code}" @ONLY)

file(READ "${core}/ScintillaBase.cxx" code)
omit("\tlistType = 0;" "\n}\n\nScintillaBase::~")
omit("void ScintillaBase::InsertCharacter(" "void ScintillaBase::Command(")
omit("int ScintillaBase::KeyCommand(" "void ScintillaBase::MoveImeCarets(")
omit("void ScintillaBase::AutoCompleteInsert(" "bool ScintillaBase::ShouldDisplayPopup(")
omit("\tAutoCompleteCancel();" "\tEditor::CancelModes();")
string(FIND "${code}" "namespace Scintilla::Internal {" lexer)
string(SUBSTRING "${code}" 0 ${lexer} code)
file(CONFIGURE OUTPUT "${output}/ScintillaBase.cxx" CONTENT "${code}" @ONLY)
set(commands "${code}")

file(READ "${win}/PlatWin.cxx" code)
string(REPLACE "ListBoxX_Register();" "" code "${code}")
string(REPLACE "ListBoxX_Unregister();" "" code "${code}")
file(CONFIGURE OUTPUT "${output}/PlatWin.cxx" CONTENT "${code}" @ONLY)

file(READ "${win}/ScintillaWin.cxx" code)
# Wclar does not use Rich Edit's ANSI search or printer pagination.
omit("case EM_FINDTEXTEX:" "case EM_GETFIRSTVISIBLELINE:")
omit("void CTPaint(" "enum : UINT_PTR { invalidTimerID")
omit("void CreateCallTipWindow(" "void AddToPopUp(")
omit("// if autocomplete list active" "// Treat Shift+WM_MOUSEWHEEL")
string(REPLACE "const HWND wCT = HwndFromWindow(ct.wCallTip);" "" code "${code}")
string(REPLACE " || (wOther == wCT)" "" code "${code}")
omit("void ScintillaWin::CreateCallTipWindow(" "void ScintillaWin::AddToPopUp(")
omit("// Register the CallTip class" "\n}\n\nbool ScintillaWin::Register(")
omit("if (0 != callClassAtom)" "return result;\n}\n\nbool ScintillaWin::HasCaretSizeChanged")
omit("void ScintillaWin::CTPaint(" "sptr_t ScintillaWin::DirectFunction(")
file(CONFIGURE OUTPUT "${output}/ScintillaWin.cxx" CONTENT "${code}" @ONLY)
string(APPEND commands "${code}")

# Diff highlighting uses boxes. Windows inline IME also draws dots, thick
# composition lines and a straight box for the active conversion.
file(READ "${core}/Indicator.cxx" code)
omit("case IndicatorStyle::Squiggle:" "case IndicatorStyle::Hidden:")
omit("case IndicatorStyle::Gradient:" "case IndicatorStyle::Dots:")
omit("case IndicatorStyle::Point:" "default:\n\t\t// Either IndicatorStyle::Plain")
file(CONFIGURE OUTPUT "${output}/Indicator.cxx" CONTENT "${code}" @ONLY)

# The gutter uses Plus, ShortArrow, Background and LeftRect. Folding is
# implemented with ShowLines/HideLines and does not use lexer fold symbols.
file(READ "${core}/LineMarker.cxx" code)
omit("if ((markType == MarkerSymbol::Pixmap)" "// Restrict most shapes")
omit("case MarkerSymbol::RoundRect:" "case MarkerSymbol::Plus:")
omit("case MarkerSymbol::Minus:" "case MarkerSymbol::Empty:")
omit("case MarkerSymbol::DotDotDot:" "case MarkerSymbol::ShortArrow:")
omit("case MarkerSymbol::Bar:" "default:\n\t\tif (markType >= MarkerSymbol::Character)")
file(CONFIGURE OUTPUT "${output}/LineMarker.cxx" CONTENT "${code}" @ONLY)

# Scintilla's optional saved-line change tracking is never enabled.
# Leave the separate undo/redo history and save points intact.
file(READ "${core}/CellBuffer.cxx" code)
string(REGEX REPLACE "if \\(changeHistory[^\n]*\\) \\{[^{}]*\\}" "" code "${code}")
file(CONFIGURE OUTPUT "${output}/CellBuffer.cxx" CONTENT "${code}" @ONLY)

# Indicators and annotations are independent of the per-byte lexer style buffer.
file(READ "${core}/EditModel.cxx" code)
string(REPLACE "new Document(DocumentOption::Default)" "new Document(DocumentOption::StylesNone)" code "${code}")
file(CONFIGURE OUTPUT "${output}/EditModel.cxx" CONTENT "${code}" @ONLY)

# Include the default keymap and Win32 edit-control translations, as well as
# SCI_* calls from Wclar. Keep case labels that share a body together.
file(READ "${core}/KeyMap.cxx" keymap)
string(REGEX MATCHALL "Message::[A-Za-z0-9_]+" native "${commands}${keymap}")
string(REPLACE "Message::" "SCI_" native "${native}")
string(TOUPPER "${native}" keep)
set(client "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/text_diff.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${client}")
file(READ "${client}" calls)
string(REGEX MATCHALL "SCI_[A-Z0-9_]+" messages "${calls}")
# Keep the queries used to check the rendered view independently of the setters.
list(APPEND keep ${messages} SCI_STYLEGETFORE SCI_STYLEGETBACK SCI_GETWRAPMODE
    SCI_ANNOTATIONGETLINES SCI_GETVIEWEOL SCI_GETLINEVISIBLE)
list(REMOVE_DUPLICATES keep)

file(READ "${core}/Editor.cxx" code)
# Macro recording cannot be activated by the diff editor.
string(REGEX REPLACE "if \\(recordingMacro[^\n]*\\) \\{[^\n]*\n[^\n]*\n[^\n]*\n[\t ]*\\}" "" code "${code}")
string(REPLACE "if (recordingMacro)\n\t\tNotifyMacroRecord(iMessage, wParam, lParam);" "" code "${code}")
string(FIND "${code}" "sptr_t Editor::WndProc(" start)
string(SUBSTRING "${code}" 0 ${start} editor)
string(SUBSTRING "${code}" ${start} -1 dispatch)
string(FIND "${dispatch}" "\n\tdefault:" end)
string(SUBSTRING "${dispatch}" ${end} -1 tail)
string(SUBSTRING "${dispatch}" 0 ${end} dispatch)
string(REPLACE ";" "\\;" dispatch "${dispatch}")
string(REGEX REPLACE "((\n\tcase Message::[A-Za-z0-9_]+ *:)+)" ";\\1" groups "${dispatch}")
list(GET groups 0 head)
string(APPEND editor "${head}")
foreach(group IN LISTS groups)
    string(REGEX MATCHALL "case Message::[A-Za-z0-9_]+" labels "${group}")
    foreach(label IN LISTS labels)
        string(REPLACE "case Message::" "SCI_" name "${label}")
        string(TOUPPER "${name}" name)
        if(name IN_LIST keep)
            string(APPEND editor "${group}")
            break()
        endif()
    endforeach()
endforeach()
file(CONFIGURE OUTPUT "${output}/Editor.cxx" CONTENT "${editor}${tail}" @ONLY)

add_library(scintilla STATIC ${sources} "${output}/Editor.cxx" "${output}/PlatWin.cxx" "${output}/EditModel.cxx"
    "${output}/Indicator.cxx" "${output}/LineMarker.cxx" "${output}/CellBuffer.cxx"
    "${output}/ScintillaBase.cxx" "${output}/ScintillaWin.cxx")
target_include_directories(scintilla PUBLIC "${scintilla_SOURCE_DIR}/include" PRIVATE "${core}" "${win}")
set_property(SOURCE "${output}/CellBuffer.cxx" "${core}/PositionCache.cxx"
    APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:/Ot;/Oi>")
