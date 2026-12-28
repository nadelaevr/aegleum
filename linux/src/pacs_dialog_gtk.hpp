#pragma once

// Only the controls live here. Queries, stream ingestion, C-MOVE jobs,
// C-STORE and delivery of the results are shared with the Win32 dialog.
namespace pacs_dialog {
inline LRESULT proc(HWND, UINT, WPARAM, LPARAM);
inline std::wstring controlText(HWND control) {
  return linuxWide(gtk_entry_get_text(GTK_ENTRY(control)));
}
inline void setStatus(const std::wstring& text) {
  if (g.window) SetWindowTextW(g.status, text.c_str());
}
inline int selectedServerIndex() { return gtk_combo_box_get_active(GTK_COMBO_BOX(g.servers)); }
inline void setPatientId(const std::string& id) { gtk_entry_set_text(GTK_ENTRY(g.patientId), id.c_str()); }
inline std::wstring retrieveFolder(std::size_t) {
  wchar_t temp[MAX_PATH]{};
  if (!GetTempPathW(MAX_PATH, temp)) return {};
  std::string path = linuxUtf8(temp) + "pet-viewer-pacs-XXXXXX";
  return g_mkdtemp(path.data()) ? linuxWide(path) : std::wstring{};
}

inline void showNode() {
  const int i = selectedServerIndex();
  if (i < 0 || i >= int(g.nodes.size())) return;
  const auto& n = g.nodes[i];
  if (g.ae) SetWindowTextW(g.ae, widenText(n.aeTitle).c_str());
  if (g.host) SetWindowTextW(g.host, widenText(n.host).c_str());
  if (g.port) SetWindowTextW(g.port, std::to_wstring(n.port).c_str());
  if (g.localAe) SetWindowTextW(g.localAe, g.localAeValue.c_str());
  if (g.localPort) SetWindowTextW(g.localPort, std::to_wstring(g.localPortValue).c_str());
}
inline void refreshServers(int index) {
  auto* servers = GTK_COMBO_BOX_TEXT(g.servers);
  gtk_combo_box_text_remove_all(servers);
  for (const auto& node : g.nodes)
    gtk_combo_box_text_append_text(servers, (node.aeTitle + " · " + node.host).c_str());
  gtk_combo_box_set_active(GTK_COMBO_BOX(servers), std::min(index, int(g.nodes.size()) - 1));
  showNode();
  SetWindowTextW(g.localAe, g.localAeValue.c_str());
  SetWindowTextW(g.localPort, std::to_wstring(g.localPortValue).c_str());
}
inline void saveNodes() {
  g_pacsPanel.nodes = g.nodes;
  g_pacsPanel.localAe = g.localAeValue;
  g_pacsLocalPort = g.localPortValue;
  setStatus(pacsSaveNodes() ? L"Настройки сохранены" : widenText(pacsStatus()));
}
inline void saveNode() {
  const int index = selectedServerIndex();
  const auto ae = narrowText(controlText(g.ae)), host = narrowText(controlText(g.host));
  const int port = _wtoi(controlText(g.port).c_str()), local = _wtoi(controlText(g.localPort).c_str());
  if (index < 0 || ae.empty() || host.empty() || port <= 0 || port > 65535 ||
      controlText(g.localAe).empty() || local <= 0 || local > 65535) {
    setStatus(L"Проверьте AE, хост и порты (1..65535)");
    return;
  }
  g.nodes[index] = {ae, host, static_cast<std::uint16_t>(port)};
  g.localAeValue = controlText(g.localAe);
  g.localPortValue = local;
  saveNodes();
  refreshServers(index);
}

// Column zero stores the original result index, never the visible row number.
// Sorting/filtering must not change which study or series gets downloaded.
inline GtkListStore* rows(HWND view) {
  return GTK_LIST_STORE(gtk_tree_view_get_model(GTK_TREE_VIEW(view)));
}
inline void clearSeriesRows() { gtk_list_store_clear(rows(g.series)); }
inline void clearStudyRows() {
  gtk_list_store_clear(rows(g.studies));
  clearSeriesRows();
}
inline std::vector<int> selected(HWND view) {
  std::vector<int> result;
  gtk_tree_selection_selected_foreach(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)),
      [](GtkTreeModel* model, GtkTreePath*, GtkTreeIter* iter, gpointer data) {
        int index;
        gtk_tree_model_get(model, iter, 0, &index, -1);
        static_cast<std::vector<int>*>(data)->push_back(index);
      }, &result);
  return result;
}
inline std::vector<int> selectedStudyIndices() { return selected(g.studies); }
inline std::vector<int> selectedSeriesIndices() { return selected(g.series); }

inline void populateSeriesListFromCache() {
  clearSeriesRows();
  int i = 0;
  for (const auto& series : g.seriesFound) {
    GtkTreeIter iter;
    gtk_list_store_insert_with_values(rows(g.series), &iter, -1, 0, i, 1, std::to_string(i+1).c_str(),
        2, series.seriesNumber.c_str(), 3, series.modality.c_str(), 4, series.seriesDescription.c_str(),
        5, series.imageCount > 0 ? std::to_string(series.imageCount).c_str() : "", -1);
    ++i;
  }
}
inline bool filling = false;
inline void fillStudyList(bool autoRequestSeries = true) {
  filling = true;
  clearStudyRows();
  const auto modality = gtk_combo_box_get_active_id(GTK_COMBO_BOX(g.modality));
  auto* view = GTK_TREE_VIEW(g.studies);
  auto* selection = gtk_tree_view_get_selection(view);
  for (int i = 0; i < int(g.found.size()); ++i) {
    const auto& study = g.found[i];
    if (modality && *modality && study.modalities.find(modality) == std::string::npos) continue;
    auto date = dicomDateText(study.studyDate);
    if (!study.studyTime.empty()) date += L" " + dicomTimeText(study.studyTime);
    GtkTreeIter iter;
    gtk_list_store_insert_with_values(rows(g.studies), &iter, -1, 0, i, 1, linuxUtf8(date).c_str(),
        2, linuxUtf8(patientNameText(study.patientName)).c_str(),
        3, linuxUtf8(dicomDateText(study.patientBirthDate)).c_str(), 4, study.patientId.c_str(),
        5, study.modalities.c_str(), 6, study.studyDescription.c_str(), 7, study.accessionNumber.c_str(),
        8, study.sourceServer.c_str(), -1);
    if (!autoRequestSeries && i == g.seriesStudy) gtk_tree_selection_select_iter(selection, &iter);
  }
  GtkTreeIter first;
  if (!gtk_tree_selection_count_selected_rows(selection) &&
      gtk_tree_model_get_iter_first(GTK_TREE_MODEL(rows(g.studies)), &first))
    gtk_tree_selection_select_iter(selection, &first);
  filling = false;
  const auto indices = selectedStudyIndices();
  if (indices.empty()) {
    ++seriesRequest;
    g.seriesStudy = -1;
    g.seriesFound.clear();
  } else if (autoRequestSeries || g.seriesStudy != indices.front()) requestSeries(indices.front());
  else populateSeriesListFromCache();
}

inline gboolean contextMenu(HWND widget, GdkEventButton* event, gpointer) {
  if (event->button != 3) return FALSE;
  GtkTreePath* path = nullptr;
  auto* view = GTK_TREE_VIEW(widget);
  if (!gtk_tree_view_get_path_at_pos(view, event->x, event->y, &path, nullptr, nullptr, nullptr))
    return FALSE;
  auto* selection = gtk_tree_view_get_selection(view);
  if (!gtk_tree_selection_path_is_selected(selection, path)) {
    gtk_tree_selection_unselect_all(selection);
    gtk_tree_selection_select_path(selection, path);
  }
  gtk_tree_path_free(path);
  auto menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, 1, L"Скачать");
  AppendMenuW(menu, MF_STRING, 2, L"Добавить к текущему");
  AppendMenuW(menu, MF_STRING, 3, L"Открыть в другом окне");
  if (widget == g.studies)
    AppendMenuW(menu, MF_STRING, 4, L"Найти все исследования пациента по всем серверам ПАКСа");
  const int command = TrackPopupMenu(menu, TPM_RETURNCMD, event->x_root, event->y_root, 0, g.window, nullptr);
  DestroyMenu(menu);
  if (command == 4) {
    const auto studies = selectedStudyIndices();
    if (!studies.empty()) startFindPatientAllServers(g.found[studies.front()].patientId);
  } else if (command > 0) {
    if (widget == g.studies) startRetrieve(command - 1);
    else startRetrieveSelectedSeries(command - 1);
  }
  return TRUE;
}

inline HWND table(HWND box, std::initializer_list<const char*> titles, bool studies) {
  std::vector<GType> columns(titles.size()+1, G_TYPE_STRING);
  columns[0] = G_TYPE_INT;
  auto* model = gtk_list_store_newv(columns.size(), columns.data());
  auto* view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(model));
  auto* tree = GTK_TREE_VIEW(view);
  gtk_tree_selection_set_mode(gtk_tree_view_get_selection(tree), GTK_SELECTION_MULTIPLE);
  gtk_tree_view_set_grid_lines(tree, GTK_TREE_VIEW_GRID_LINES_BOTH);
  int i = 0;
  for (auto* title : titles) {
    auto* col = gtk_tree_view_column_new_with_attributes(title, gtk_cell_renderer_text_new(),
                                                          "text", ++i, nullptr);
    gtk_tree_view_column_set_resizable(col, TRUE);
    gtk_tree_view_column_set_expand(col, studies ? i == 6 : i == 4);
    gtk_tree_view_append_column(tree, col);
    if (studies) {
      gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(model), i,
          [](GtkTreeModel* m, GtkTreeIter* a, GtkTreeIter* b, gpointer col) -> gint {
            int ia, ib;
            gtk_tree_model_get(m, a, 0, &ia, -1);
            gtk_tree_model_get(m, b, 0, &ib, -1);
            return compareStudies(ia, ib, GPOINTER_TO_INT(col));
          }, GINT_TO_POINTER(i-1), nullptr);
      gtk_tree_view_column_set_sort_column_id(col, i);
    }
  }
  if (studies) {
    gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(model), 1, GTK_SORT_ASCENDING);
    g_signal_connect(gtk_tree_view_get_selection(tree), "changed", G_CALLBACK(+[](GtkTreeSelection*, gpointer) {
      if (filling || !g.window) return;
      const auto indices = selectedStudyIndices();
      if (!indices.empty() && indices.front() != g.seriesStudy) requestSeries(indices.front());
    }), nullptr);
  }
  g_object_unref(model);
  g_signal_connect(view, "button-press-event", G_CALLBACK(contextMenu), nullptr);
  g_signal_connect(view, "row-activated", G_CALLBACK(+[](HWND view, GtkTreePath*, GtkTreeViewColumn*, gpointer) {
    if (view == g.studies) startRetrieve(); else startRetrieveSelectedSeries(0);
  }), nullptr);
  auto* scroll = gtk_scrolled_window_new(nullptr, nullptr);
  gtk_widget_set_size_request(scroll, -1, studies ? 140 : 90);
  gtk_container_add(GTK_CONTAINER(scroll), view);
  if (GTK_IS_PANED(box)) {
    if (studies) gtk_paned_pack1(GTK_PANED(box), scroll, TRUE, FALSE);
    else gtk_paned_pack2(GTK_PANED(box), scroll, TRUE, FALSE);
  } else {
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
  }
  return view;
}

inline void chooseDate() {
  auto* dialog = gtk_dialog_new_with_buttons("Дата исследования", GTK_WINDOW(g.window), GTK_DIALOG_MODAL,
      "Любая", 1, "Вчера", 2, "Сегодня", 3, "Выбрать", 4, nullptr);
  auto* calendar = gtk_calendar_new();
  gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), calendar);
  gtk_widget_show_all(dialog);
  int response = gtk_dialog_run(GTK_DIALOG(dialog));
  char text[32]{};
  if (response == 4) {
    guint year, month, day;
    gtk_calendar_get_date(GTK_CALENDAR(calendar), &year, &month, &day);
    std::snprintf(text, sizeof(text), "%04u%02u%02u", year, month + 1, day);
  } else if (response == 2 || response == 3) {
    auto* now = g_date_time_new_now_local();
    auto* date = g_date_time_add_days(now, response - 3);
    auto* value = g_date_time_format(date, "%Y%m%d");
    g_strlcpy(text, value, sizeof(text));
    g_free(value);
    g_date_time_unref(date);
    g_date_time_unref(now);
  }
  gtk_widget_destroy(dialog);
  if (response > 0) {
    gtk_entry_set_text(GTK_ENTRY(g.date), text);
    startFind();
  }
}

inline void openSettingsDialog(HWND owner = nullptr) {
  pacsLoadNodes();
  if (g.nodes.empty() && !g_pacsPanel.nodes.empty()) {
    g.nodes = g_pacsPanel.nodes;
    g.localAeValue = g_pacsPanel.localAe;
    g.localPortValue = g_pacsLocalPort;
  }
  GtkWindow* parentWin = owner ? GTK_WINDOW(owner) : (g.window ? GTK_WINDOW(g.window) : nullptr);
  auto* dlg = gtk_dialog_new_with_buttons(
      "Настройки PACS и локального приёмника", parentWin, GTK_DIALOG_MODAL,
      "Закрыть", GTK_RESPONSE_CLOSE, nullptr);
  gtk_window_set_default_size(GTK_WINDOW(dlg), 540, 320);
  auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
  auto* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);
  gtk_box_pack_start(GTK_BOX(area), vbox, TRUE, TRUE, 0);

  auto* lbl1 = gtk_label_new("Удалённые серверы PACS");
  gtk_label_set_xalign(GTK_LABEL(lbl1), 0);
  gtk_box_pack_start(GTK_BOX(vbox), lbl1, FALSE, FALSE, 0);

  auto* r1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(vbox), r1, FALSE, FALSE, 0);
  auto* combo = gtk_combo_box_text_new();
  gtk_box_pack_start(GTK_BOX(r1), combo, TRUE, TRUE, 0);
  auto* btnAdd = gtk_button_new_with_label("Добавить");
  auto* btnDel = gtk_button_new_with_label("Удалить");
  auto* btnEcho = gtk_button_new_with_label("Проверить");
  gtk_box_pack_start(GTK_BOX(r1), btnAdd, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r1), btnDel, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r1), btnEcho, FALSE, FALSE, 0);

  auto* r2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(vbox), r2, FALSE, FALSE, 0);
  auto* eAe = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(eAe), "AE Title");
  auto* eHost = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(eHost), "Хост / IP");
  auto* ePort = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(ePort), "Порт");
  gtk_entry_set_width_chars(GTK_ENTRY(ePort), 7);
  gtk_box_pack_start(GTK_BOX(r2), gtk_label_new("AE:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r2), eAe, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r2), gtk_label_new("Хост:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r2), eHost, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(r2), gtk_label_new("Порт:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r2), ePort, FALSE, FALSE, 0);

  auto* lbl2 = gtk_label_new("Локальный приёмник (DICOM SCP для C-MOVE)");
  gtk_label_set_xalign(GTK_LABEL(lbl2), 0);
  gtk_box_pack_start(GTK_BOX(vbox), lbl2, FALSE, FALSE, 4);

  auto* r3 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(vbox), r3, FALSE, FALSE, 0);
  auto* eLocalAe = gtk_entry_new();
  gtk_entry_set_text(GTK_ENTRY(eLocalAe), linuxUtf8(g.localAeValue).c_str());
  auto* eLocalPort = gtk_entry_new();
  gtk_entry_set_width_chars(GTK_ENTRY(eLocalPort), 7);
  gtk_entry_set_text(GTK_ENTRY(eLocalPort), std::to_string(g.localPortValue).c_str());
  gtk_box_pack_start(GTK_BOX(r3), gtk_label_new("Свой AE:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r3), eLocalAe, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(r3), gtk_label_new("Порт SCP:"), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(r3), eLocalPort, FALSE, FALSE, 0);

  auto* r4 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(vbox), r4, FALSE, FALSE, 4);
  auto* statusLbl = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(statusLbl), 0);
  auto* btnSave = gtk_button_new_with_label("Сохранить");
  gtk_box_pack_start(GTK_BOX(r4), statusLbl, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(r4), btnSave, FALSE, FALSE, 0);

  struct SetCtx {
    GtkWidget *combo, *eAe, *eHost, *ePort, *eLocalAe, *eLocalPort, *statusLbl;
  } ctx{combo, eAe, eHost, ePort, eLocalAe, eLocalPort, statusLbl};

  auto fillFields = +[](SetCtx* c) {
    const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(c->combo));
    if (i >= 0 && i < int(g.nodes.size())) {
      const auto& n = g.nodes[i];
      gtk_entry_set_text(GTK_ENTRY(c->eAe), n.aeTitle.c_str());
      gtk_entry_set_text(GTK_ENTRY(c->eHost), n.host.c_str());
      gtk_entry_set_text(GTK_ENTRY(c->ePort), std::to_string(n.port).c_str());
    } else {
      gtk_entry_set_text(GTK_ENTRY(c->eAe), "");
      gtk_entry_set_text(GTK_ENTRY(c->eHost), "");
      gtk_entry_set_text(GTK_ENTRY(c->ePort), "");
    }
  };
  auto refillCombo = +[](SetCtx* c, int sel) {
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c->combo));
    for (const auto& n : g.nodes) {
      std::string label = n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")";
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->combo), label.c_str());
    }
    if (!g.nodes.empty()) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(c->combo), std::clamp(sel, 0, int(g.nodes.size()) - 1));
    }
  };

  refillCombo(&ctx, selectedServerIndex() >= 0 ? selectedServerIndex() : 0);
  fillFields(&ctx);

  g_signal_connect_swapped(combo, "changed", G_CALLBACK(fillFields), &ctx);
  auto onAdd = +[](GtkButton*, gpointer p) {
    auto* c = static_cast<SetCtx*>(p);
    g.nodes.push_back({"NEW_PACS", "127.0.0.1", 104});
    const int ni = int(g.nodes.size()) - 1;
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->combo), "NEW_PACS (127.0.0.1:104)");
    gtk_combo_box_set_active(GTK_COMBO_BOX(c->combo), ni);
    gtk_label_set_text(GTK_LABEL(c->statusLbl), "Заполните AE, хост, порт и нажмите «Сохранить»");
  };
  g_signal_connect(btnAdd, "clicked", G_CALLBACK(onAdd), &ctx);
  auto onDel = +[](GtkButton*, gpointer p) {
    auto* c = static_cast<SetCtx*>(p);
    const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(c->combo));
    if (i < 0 || i >= int(g.nodes.size())) return;
    g.nodes.erase(g.nodes.begin() + i);
    saveNodes();
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c->combo));
    for (const auto& n : g.nodes) {
      std::string label = n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")";
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->combo), label.c_str());
    }
    if (!g.nodes.empty()) gtk_combo_box_set_active(GTK_COMBO_BOX(c->combo), std::max(0, i - 1));
    gtk_label_set_text(GTK_LABEL(c->statusLbl), "Сервер удалён");
  };
  g_signal_connect(btnDel, "clicked", G_CALLBACK(onDel), &ctx);
  auto onEcho = +[](GtkButton*, gpointer p) {
    auto* c = static_cast<SetCtx*>(p);
    const std::string ae = gtk_entry_get_text(GTK_ENTRY(c->eAe));
    const std::string host = gtk_entry_get_text(GTK_ENTRY(c->eHost));
    const int port = std::atoi(gtk_entry_get_text(GTK_ENTRY(c->ePort)));
    const std::string local = gtk_entry_get_text(GTK_ENTRY(c->eLocalAe));
    if (ae.empty() || host.empty() || port <= 0 || port > 65535) {
      gtk_label_set_text(GTK_LABEL(c->statusLbl), "Укажите AE, хост и порт (1..65535)");
      return;
    }
    std::string err;
    const bool ok = pet::PacsClient(local.empty() ? "PETVIEWER" : local)
                        .echo(pet::PacsNode{ae, host, static_cast<std::uint16_t>(port)}, err);
    const std::string msg = ok ? ("C-ECHO OK: " + ae) : ("Ошибка C-ECHO: " + err);
    gtk_label_set_text(GTK_LABEL(c->statusLbl), msg.c_str());
  };
  g_signal_connect(btnEcho, "clicked", G_CALLBACK(onEcho), &ctx);
  auto onSave = +[](GtkButton*, gpointer p) {
    auto* c = static_cast<SetCtx*>(p);
    const int i = gtk_combo_box_get_active(GTK_COMBO_BOX(c->combo));
    if (i >= 0 && i < int(g.nodes.size())) {
      const std::string ae = gtk_entry_get_text(GTK_ENTRY(c->eAe));
      const std::string host = gtk_entry_get_text(GTK_ENTRY(c->eHost));
      const int port = std::atoi(gtk_entry_get_text(GTK_ENTRY(c->ePort)));
      if (ae.empty() || host.empty() || port <= 0 || port > 65535) {
        gtk_label_set_text(GTK_LABEL(c->statusLbl), "AE, хост и порт (1..65535) обязательны");
        return;
      }
      g.nodes[i] = pet::PacsNode{ae, host, static_cast<std::uint16_t>(port)};
      gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c->combo));
      for (const auto& n : g.nodes) {
        std::string label = n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")";
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->combo), label.c_str());
      }
      gtk_combo_box_set_active(GTK_COMBO_BOX(c->combo), i);
    }
    const std::string lae = gtk_entry_get_text(GTK_ENTRY(c->eLocalAe));
    const int lp = std::atoi(gtk_entry_get_text(GTK_ENTRY(c->eLocalPort)));
    if (!lae.empty()) g.localAeValue = linuxWide(lae);
    if (lp > 0 && lp < 65536) g.localPortValue = lp;
    saveNodes();
    if (g.servers) refreshServers(std::max(i, 0));
    gtk_label_set_text(GTK_LABEL(c->statusLbl), "Настройки PACS и приёма сохранены");
  };
  g_signal_connect(btnSave, "clicked", G_CALLBACK(onSave), &ctx);

  gtk_widget_show_all(dlg);
  gtk_dialog_run(GTK_DIALOG(dlg));
  gtk_widget_destroy(dlg);
  if (g.servers) refreshServers(std::max(selectedServerIndex(), 0));
}

inline void openSendDialog(HWND owner, const std::wstring& scopeTitle,
                           std::vector<std::filesystem::path> files) {
  pacsLoadNodes();
  g.nodes = g_pacsPanel.nodes;
  g.localAeValue = g_pacsPanel.localAe;
  g.localPortValue = g_pacsLocalPort;

  auto* dlg = gtk_dialog_new_with_buttons(
      "Отправить в PACS", owner ? GTK_WINDOW(owner) : nullptr, GTK_DIALOG_MODAL, nullptr);
  gtk_window_set_default_size(GTK_WINDOW(dlg), 490, 220);
  auto* area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
  auto* vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(vbox), 12);
  gtk_box_pack_start(GTK_BOX(area), vbox, TRUE, TRUE, 0);

  auto* lblScope = gtk_label_new(linuxUtf8(scopeTitle).c_str());
  gtk_label_set_xalign(GTK_LABEL(lblScope), 0);
  gtk_label_set_ellipsize(GTK_LABEL(lblScope), PANGO_ELLIPSIZE_END);
  gtk_box_pack_start(GTK_BOX(vbox), lblScope, FALSE, FALSE, 0);

  auto* rSrv = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(vbox), rSrv, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(rSrv), gtk_label_new("Сервер PACS:"), FALSE, FALSE, 0);
  auto* combo = gtk_combo_box_text_new();
  gtk_box_pack_start(GTK_BOX(rSrv), combo, TRUE, TRUE, 0);
  auto* btnGear = gtk_button_new_with_label("⚙");
  gtk_widget_set_tooltip_text(btnGear, "Настройки PACS и приёма");
  gtk_box_pack_start(GTK_BOX(rSrv), btnGear, FALSE, FALSE, 0);

  auto* pbar = gtk_progress_bar_new();
  gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(pbar), TRUE);
  gtk_box_pack_start(GTK_BOX(vbox), pbar, FALSE, FALSE, 4);

  auto* lblStatus = gtk_label_new("Выберите сервер PACS и нажмите «Отправить»");
  gtk_label_set_xalign(GTK_LABEL(lblStatus), 0);
  gtk_label_set_ellipsize(GTK_LABEL(lblStatus), PANGO_ELLIPSIZE_END);
  gtk_box_pack_start(GTK_BOX(vbox), lblStatus, FALSE, FALSE, 0);

  auto* rBtn = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_end(GTK_BOX(vbox), rBtn, FALSE, FALSE, 0);
  auto* btnClose = gtk_button_new_with_label("Закрыть");
  auto* btnStart = gtk_button_new_with_label("Отправить");
  gtk_box_pack_end(GTK_BOX(rBtn), btnClose, FALSE, FALSE, 0);
  gtk_box_pack_end(GTK_BOX(rBtn), btnStart, FALSE, FALSE, 0);

  struct SendCtx {
    GtkWidget *dlg, *combo, *pbar, *lblStatus, *btnStart, *btnClose;
    std::vector<std::filesystem::path> files;
    std::atomic<bool> cancel{false};
    std::atomic<bool> running{false};
    std::atomic<bool> finished{false};
    std::atomic<std::size_t> processed{0};
    std::atomic<std::size_t> sent{0};
    std::mutex mu;
    std::string finalMsg;
  } ctx{dlg, combo, pbar, lblStatus, btnStart, btnClose, std::move(files)};

  auto refill = [](GtkWidget* c) {
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c));
    for (const auto& n : g.nodes) {
      std::string label = n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")";
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), label.c_str());
    }
    if (!g.nodes.empty()) gtk_combo_box_set_active(GTK_COMBO_BOX(c), 0);
  };
  refill(combo);

  g_signal_connect(btnGear, "clicked", G_CALLBACK(+[](GtkButton*, gpointer p) {
    auto* c = static_cast<SendCtx*>(p);
    if (c->running.load()) return;
    openSettingsDialog(c->dlg);
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(c->combo));
    for (const auto& n : g.nodes) {
      std::string label = n.aeTitle + " (" + n.host + ":" + std::to_string(n.port) + ")";
      gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c->combo), label.c_str());
    }
    if (!g.nodes.empty()) gtk_combo_box_set_active(GTK_COMBO_BOX(c->combo), 0);
  }), &ctx);

  auto onSendStart = +[](GtkButton*, gpointer p) {
    auto* c = static_cast<SendCtx*>(p);
    if (c->running.load()) return;
    const int sel = gtk_combo_box_get_active(GTK_COMBO_BOX(c->combo));
    if (sel < 0 || sel >= int(g.nodes.size())) {
      gtk_label_set_text(GTK_LABEL(c->lblStatus), "Сначала добавьте и выберите сервер PACS (кнопка ⚙)");
      return;
    }
    if (c->files.empty()) {
      gtk_label_set_text(GTK_LABEL(c->lblStatus), "Нет DICOM-файлов для отправки");
      return;
    }
    const pet::PacsNode node = g.nodes[sel];
    const std::string local = linuxUtf8(effectiveLocalAe());
    c->cancel.store(false);
    c->running.store(true);
    c->finished.store(false);
    c->processed.store(0);
    c->sent.store(0);
    gtk_widget_set_sensitive(c->btnStart, FALSE);
    gtk_widget_set_sensitive(c->combo, FALSE);
    gtk_button_set_label(GTK_BUTTON(c->btnClose), "Отменить");
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(c->pbar), 0.0);

    std::thread([c, node, local]() {
      std::lock_guard<std::mutex> lock(associationMutex);
      pet::PacsClient client(local.empty() ? "PETVIEWER" : local);
      std::size_t sent = 0, failed = 0;
      std::string lastErr;
      const std::size_t total = c->files.size();
      for (std::size_t i = 0; i < total; ++i) {
        if (c->cancel.load()) break;
        std::string err;
        if (client.store(node, c->files[i], err)) ++sent;
        else { ++failed; lastErr = err; }
        c->processed.store(i + 1);
        c->sent.store(sent);
      }
      {
        std::lock_guard<std::mutex> lk(c->mu);
        if (c->cancel.load()) {
          c->finalMsg = "Отменено: отправлено " + std::to_string(sent) + " из " + std::to_string(total);
        } else if (failed == 0) {
          c->finalMsg = "Готово: отправлено " + std::to_string(sent) + " из " + std::to_string(total) +
                        " в " + node.aeTitle;
        } else {
          c->finalMsg = "Отправлено " + std::to_string(sent) + "/" + std::to_string(total) +
                        " (ошибок " + std::to_string(failed) + ": " + lastErr + ")";
        }
      }
      c->running.store(false);
      c->finished.store(true);
    }).detach();

    g_timeout_add(60, +[](gpointer ptr) -> gboolean {
      auto* c = static_cast<SendCtx*>(ptr);
      const std::size_t total = std::max<std::size_t>(1, c->files.size());
      const std::size_t proc = c->processed.load();
      const std::size_t sent = c->sent.load();
      gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(c->pbar), double(proc) / double(total));
      if (c->finished.load()) {
        std::string msg;
        { std::lock_guard<std::mutex> lk(c->mu); msg = c->finalMsg; }
        gtk_label_set_text(GTK_LABEL(c->lblStatus), msg.c_str());
        gtk_widget_set_sensitive(c->btnStart, TRUE);
        gtk_widget_set_sensitive(c->combo, TRUE);
        gtk_button_set_label(GTK_BUTTON(c->btnClose), "Закрыть");
        return G_SOURCE_REMOVE;
      }
      const std::string txt = "Отправка: " + std::to_string(proc) + " / " + std::to_string(total) +
                              " (успешно: " + std::to_string(sent) + ")…";
      gtk_label_set_text(GTK_LABEL(c->lblStatus), txt.c_str());
      return G_SOURCE_CONTINUE;
    }, c);
  };
  g_signal_connect(btnStart, "clicked", G_CALLBACK(onSendStart), &ctx);

  g_signal_connect(btnClose, "clicked", G_CALLBACK(+[](GtkButton*, gpointer p) {
    auto* c = static_cast<SendCtx*>(p);
    if (c->running.load()) {
      c->cancel.store(true);
      gtk_label_set_text(GTK_LABEL(c->lblStatus), "Отмена отправки…");
    } else {
      gtk_dialog_response(GTK_DIALOG(c->dlg), GTK_RESPONSE_CLOSE);
    }
  }), &ctx);

  gtk_widget_show_all(dlg);
  gtk_dialog_run(GTK_DIALOG(dlg));
  while (ctx.running.load()) {
    ctx.cancel.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  gtk_widget_destroy(dlg);
}

inline void open(HWND parent) {
  if (g.window) { SetForegroundWindow(g.window); return; }
  g.parent = parent;
  g.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  linuxTrackWindow(g.window);
  linux_window::lookup(g.window)->proc = proc;
  gtk_window_set_title(GTK_WINDOW(g.window), "Поиск и загрузка исследований из PACS");
  gtk_window_set_default_size(GTK_WINDOW(g.window), 980, 660);
  gtk_window_set_resizable(GTK_WINDOW(g.window), TRUE);
  if (parent) {
    gtk_window_set_transient_for(GTK_WINDOW(g.window), GTK_WINDOW(parent));
    gtk_window_set_destroy_with_parent(GTK_WINDOW(g.window), TRUE);
  }
  g_signal_connect(g.window, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), nullptr);
  g_signal_connect(g.window, "destroy", G_CALLBACK(+[](HWND, gpointer) {
    ++seriesRequest;
    g.window = nullptr;
  }), nullptr);
  auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_container_set_border_width(GTK_CONTAINER(box), 10);
  gtk_container_add(GTK_CONTAINER(g.window), box);
  auto row = [&] {
    auto* h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(box), h, FALSE, FALSE, 0);
    return GTK_BOX(h);
  };
  auto* line = row();
  auto add = [&](HWND child, bool expand = false) {
    gtk_box_pack_start(line, child, expand, expand, 0);
    return child;
  };
  auto button = [&](const char* label, void (*action)()) {
    auto* b = add(gtk_button_new_with_label(label));
    g_signal_connect_swapped(b, "clicked", G_CALLBACK(action), nullptr);
    return b;
  };
  auto entry = [&](const char* hint, int chars, bool expand = false) {
    auto* field = add(gtk_entry_new(), expand);
    gtk_entry_set_width_chars(GTK_ENTRY(field), chars);
    gtk_entry_set_placeholder_text(GTK_ENTRY(field), hint);
    gtk_widget_set_tooltip_text(field, hint);
    return field;
  };
  g.servers = add(gtk_combo_box_text_new(), true);
  g.modality = add(gtk_combo_box_text_new());
  for (const char* m : {"", "CT", "PT", "MR", "NM"})
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(g.modality), m, *m ? m : "Все модальности");
  gtk_combo_box_set_active(GTK_COMBO_BOX(g.modality), 0);
  button("Дата ▾", chooseDate);
  g.date = entry("ГГГГММДД", 11);
  auto* settingsBtn = add(gtk_button_new_with_label("⚙ Настройки"));
  gtk_widget_set_tooltip_text(settingsBtn, "Настройки серверов PACS и локального приёмника");
  g_signal_connect(settingsBtn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
    openSettingsDialog(g.window);
  }), nullptr);

  line = row();
  auto* nameBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  auto* lblName = gtk_label_new("ФИО / Фамилия (достаточно фамилии)");
  gtk_label_set_xalign(GTK_LABEL(lblName), 0);
  g.patient = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(g.patient), "Например: Иванов или Barabanova");
  gtk_box_pack_start(GTK_BOX(nameBox), lblName, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(nameBox), g.patient, FALSE, FALSE, 0);
  gtk_box_pack_start(line, nameBox, TRUE, TRUE, 0);

  auto* idBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  auto* lblId = gtk_label_new("ID пациента");
  gtk_label_set_xalign(GTK_LABEL(lblId), 0);
  g.patientId = gtk_entry_new();
  gtk_entry_set_width_chars(GTK_ENTRY(g.patientId), 16);
  gtk_entry_set_placeholder_text(GTK_ENTRY(g.patientId), "Например: BTV090971");
  gtk_box_pack_start(GTK_BOX(idBox), lblId, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(idBox), g.patientId, FALSE, FALSE, 0);
  gtk_box_pack_start(line, idBox, FALSE, FALSE, 0);

  auto* actBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(actBox, GTK_ALIGN_END);
  g.find = gtk_button_new_with_label("Найти");
  g_signal_connect_swapped(g.find, "clicked", G_CALLBACK(startFind), nullptr);
  g.clear = gtk_button_new_with_label("Очистить");
  g_signal_connect(g.clear, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) {
    for (auto* field : {g.patient, g.patientId, g.date}) SetWindowTextW(field, L"");
    ++seriesRequest;
    clearStudyRows();
    g.found.clear();
    g.seriesFound.clear();
    g.seriesStudy = -1;
    setStatus(L"Поиск очищен");
  }), nullptr);
  gtk_box_pack_start(GTK_BOX(actBox), g.find, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(actBox), g.clear, FALSE, FALSE, 0);
  gtk_box_pack_start(line, actBox, FALSE, FALSE, 0);

  for (auto* field : {g.patient, g.patientId, g.date})
    g_signal_connect_swapped(field, "activate", G_CALLBACK(startFind), nullptr);

  g.ae = g.host = g.port = g.localAe = g.localPort = nullptr;
  g.add = g.remove = g.echo = g.save = g.send = nullptr;

  auto* paned = gtk_paned_new(GTK_ORIENTATION_VERTICAL);
  gtk_paned_set_position(GTK_PANED(paned), 300);
  gtk_box_pack_start(GTK_BOX(box), paned, TRUE, TRUE, 0);
  g.studies = table(paned, {"Дата", "ФИО пациента", "Дата рожд.", "ID пациента", "Мод.",
                            "Описание исследования", "Accession", "Сервер"}, true);
  g.series = table(paned, {"#", "Номер", "Мод.", "Описание серии", "Срезов"}, false);

  line = row();
  g.status = add(gtk_label_new("Выберите сервер и найдите исследование"), true);
  gtk_label_set_xalign(GTK_LABEL(g.status), 0);
  gtk_label_set_ellipsize(GTK_LABEL(g.status), PANGO_ELLIPSIZE_END);
  g.open = button("Скачать", [] {
    if (selectedSeriesIndices().empty()) startRetrieve(); else startRetrieveSelectedSeries(0);
  });
  g_signal_connect_swapped(g.servers, "changed", G_CALLBACK(showNode), nullptr);
  g_signal_connect_swapped(g.modality, "changed", G_CALLBACK(+[] { fillStudyList(); }), nullptr);
  pacsLoadNodes();
  g.nodes = g_pacsPanel.nodes;
  g.localAeValue = g_pacsPanel.localAe;
  g.localPortValue = g_pacsLocalPort;
  refreshServers(0);
  gtk_widget_show_all(g.window);
  SetFocus(g.patient);
}
}  // namespace pacs_dialog
