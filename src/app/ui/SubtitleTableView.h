/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QTableView>

class SubtitleTableModel;

// The subtitle table: multi-row selection, persisted column widths,
// the Subtitle column filling the free room, a page-aware "bring into view", drag & drop of
// files handled by the window. Port of the JubFrame `SubTable` set-up.
class SubtitleTableView : public QTableView {
    Q_OBJECT
public:
    explicit SubtitleTableView(QWidget *parent = nullptr);

    QList<int> selectedRows() const;         // ascending
    int selectedRow() const;                 // current/first or -1
    // Java setSelectedSub: replaces the selection; negative indices skipped.
    void selectRows(const QList<int> &rows);
    void bringRowIntoView(int row);
    int visibleRowCount() const;
    // Apply the persisted widths (called after the model structure changed).
    void applyColumnWidths();
    // The header and one row: the scroll area's own minimum (its scroll bars)
    // is taller, and with the preview open a 1080p screen at 200 % cannot fit
    // the window's minimum height.
    QSize minimumSizeHint() const override;

signals:
    void filesDropped(const QStringList &paths);
    void columnWidthsChanged();
    // A plain click on the row that was already the only selected one (the
    // selection does not change, so nothing else reports it).
    void selectedRowClicked(int row);

protected:
    void keyPressEvent(QKeyEvent *e) override;
    QModelIndex moveCursor(CursorAction action, Qt::KeyboardModifiers modifiers) override;
    void mousePressEvent(QMouseEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dragMoveEvent(QDragMoveEvent *e) override;
    void dropEvent(QDropEvent *e) override;

private:
    void storeColumnWidths();
    // The column that takes the free room: the Subtitle column wherever it is,
    // the last one on screen when it is hidden.
    int fillColumn() const;
    void updateFillColumn();
    // The stored column order (not in the Java) applied to / taken from the header.
    void applyColumnOrder();
    void storeColumnOrder();
    // The real column of every header section, now and when widths were last applied.
    QList<int> currentColumns() const;
    // The width that shows a fixed-content column whole; -1 for free text columns.
    int contentWidth(int real) const;
    QList<int> shownColumns_;
    bool applying_ = false;
};
