/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/ui/SubtitleTableView.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QHeaderView>
#include <QMimeData>
#include <QApplication>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QStyledItemDelegate>

#include <algorithm>

#include "app/DroppedFiles.h"
#include "app/Theme.h"
#include "app/ui/SubtitleTableModel.h"
#include "core/options/AutoSaveOptions.h"
#include "core/os/SystemDependent.h"
#include "core/subs/Subtitles.h"

namespace {
constexpr int MIN_COLUMN_WIDTH = 10;
constexpr int MAX_COLUMN_WIDTH = 400;
constexpr int MARK_STRIPE = 5;

// Selected rows are painted here, the same on every platform: one solid band in
// the palette's active highlight, also when the table has no focus. Platform
// styles otherwise draw a pale or translucent selection (macOS without focus,
// Windows 11 with gaps between the cells) that is hard to tell from the
// pink/yellow/cyan quality marks. A marked row keeps its mark as a stripe at
// its left edge while selected.
class SelectionDelegate : public QStyledItemDelegate {
public:
    explicit SelectionDelegate(QTableView *view) : QStyledItemDelegate(view), view_(view) {}

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (!(option.state & QStyle::State_Selected)) {
            QStyledItemDelegate::paint(p, option, index);
            return;
        }
        QStyleOptionViewItem o(option);
        initStyleOption(&o, index);
        const QColor highlight = o.palette.color(QPalette::Active, QPalette::Highlight);
        const QColor text = o.palette.color(QPalette::Active, QPalette::HighlightedText);
        p->fillRect(o.rect, highlight);
        const QVariant bg = index.data(Qt::BackgroundRole);
        const int mark = bg.canConvert<QBrush>() ? markOf(bg.value<QBrush>().color()) : 0;
        const bool stripe = mark > 0 && view_->horizontalHeader()->visualIndex(index.column()) == 0;
        if (stripe) p->fillRect(QRect(o.rect.left(), o.rect.top(), MARK_STRIPE, o.rect.height()), SubtitleTableModel::markColor(mark, false));
        o.state &= ~(QStyle::State_Selected | QStyle::State_HasFocus | QStyle::State_MouseOver);
        o.backgroundBrush = Qt::NoBrush;
        o.palette.setColor(QPalette::Text, text);
        if (stripe) o.rect.adjust(MARK_STRIPE, 0, 0, 0);
        const QWidget *w = option.widget;
        QStyle *style = w ? w->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &o, p, w);
    }

private:
    // The light (full strength) colour of a mark, for the stripe.
    static int markOf(const QColor &shown) {
        for (int m = 1; m <= 5; ++m)
            if (SubtitleTableModel::markColor(m, Theme::isDark()) == shown) return m;
        return 0;
    }
    QTableView *view_;
};
}  // namespace

SubtitleTableView::SubtitleTableView(QWidget *parent) : QTableView(parent) {
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    verticalHeader()->setVisible(false);
    // Rows as low as the Java's (FlatLaf: 20 px at the 13 px font); Breeze's
    // minimum section size (30) would otherwise override the height.
    verticalHeader()->setMinimumSectionSize(0);
    verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 2);
    // Qt highlights (bold, tinted) the header sections a selection touches; with
    // whole-row selection that is every column, so the header looked selected.
    horizontalHeader()->setHighlightSections(false);
    // As low as the Java's header (FlatLaf: the font plus 3 px above and below);
    // Breeze's own margins made it about 30 % taller.
    horizontalHeader()->setFixedHeight(fontMetrics().height() + 6);
    horizontalHeader()->setSectionsMovable(true);   // the order is stored (the Java kept it for the session)
    horizontalHeader()->setMinimumSectionSize(10);
    horizontalHeader()->setMaximumSectionSize(400);
    setAcceptDrops(true);
    setShowGrid(false);
    setItemDelegate(new SelectionDelegate(this));
    setAlternatingRowColors(false);
    setWordWrap(false);
    connect(horizontalHeader(), &QHeaderView::sectionResized, this, [this](int, int, int) {
        if (!applying_) storeColumnWidths();
    });
    // Moved columns keep their widths; only the fallback fill column (the last
    // one on screen, when the Subtitle column is hidden) changes with a move.
    connect(horizontalHeader(), &QHeaderView::sectionMoved, this, [this]() {
        updateFillColumn();
        if (!applying_) storeColumnOrder();
    });
}

QSize SubtitleTableView::minimumSizeHint() const {
    const QSize base = QTableView::minimumSizeHint();
    const int h = horizontalHeader()->height() + verticalHeader()->defaultSectionSize() + 2 * frameWidth();
    return QSize(base.width(), std::min(base.height(), h));
}

QList<int> SubtitleTableView::selectedRows() const {
    QList<int> rows;
    if (!selectionModel()) return rows;
    for (const QModelIndex &idx : selectionModel()->selectedRows())
        rows.append(idx.row());
    std::sort(rows.begin(), rows.end());
    return rows;
}

int SubtitleTableView::selectedRow() const {
    const QList<int> rows = selectedRows();
    if (rows.isEmpty()) return -1;
    return rows.first();   // the lowest selected row, as the Java getSelectedRow()
}

// One selection change for the whole list, contiguous rows merged into
// ranges: selecting row by row emits selectionChanged per row, and every
// listener reads the whole selection back, which made a large selection cubic.
void SubtitleTableView::selectRows(const QList<int> &rows) {
    if (!model() || !selectionModel()) return;
    const int n = model()->rowCount();
    if (n == 0 || rows.isEmpty()) {
        selectionModel()->clearSelection();
        return;
    }
    int first = -1;
    QList<int> sorted;
    sorted.reserve(rows.size());
    for (int r : rows) {
        if (r < 0) continue;
        r = std::min(r, n - 1);
        if (first < 0) first = r;
        sorted.append(r);
    }
    std::sort(sorted.begin(), sorted.end());
    QItemSelection selection;
    const int lastColumn = model()->columnCount() - 1;
    for (int i = 0; i < sorted.size();) {
        int j = i;
        while (j + 1 < sorted.size() && sorted[j + 1] <= sorted[j] + 1) ++j;
        selection.select(model()->index(sorted[i], 0), model()->index(sorted[j], std::max(lastColumn, 0)));
        i = j + 1;
    }
    selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    if (first >= 0) {
        selectionModel()->setCurrentIndex(model()->index(first, 0), QItemSelectionModel::NoUpdate);
        bringRowIntoView(first);
    }
}

int SubtitleTableView::visibleRowCount() const {
    const int h = verticalHeader()->defaultSectionSize();
    return h > 0 ? viewport()->height() / h : 1;
}

void SubtitleTableView::bringRowIntoView(int row) {
    if (!model() || row < 0 || row >= model()->rowCount()) return;
    const int top = rowAt(0);
    const int bottom = rowAt(viewport()->height() - 1);
    const int visible = (bottom >= 0 ? bottom : model()->rowCount() - 1) - std::max(top, 0);
    const int mid = std::min(std::max(visible / 2, 0), 5);  // up to 5 rows of context
    const int n = model()->rowCount();
    if (top >= 0 && row < top)
        scrollTo(model()->index(std::min(std::max(row - mid, 0), n - 1), 0), QAbstractItemView::PositionAtTop);
    else if (bottom >= 0 && row > bottom)
        scrollTo(model()->index(std::min(std::max(row + mid, 0), n - 1), 0), QAbstractItemView::PositionAtBottom);
    else if (top < 0 || bottom < 0)
        scrollTo(model()->index(row, 0), QAbstractItemView::EnsureVisible);
}

int SubtitleTableView::fillColumn() const {
    const int text = SubtitleTableModel::realToVisible(SubtitleTableModel::ColText);
    if (text >= 0) return text;
    return horizontalHeader()->logicalIndex(horizontalHeader()->count() - 1);
}

void SubtitleTableView::updateFillColumn() {
    if (!model()) return;
    const bool wasApplying = applying_;
    applying_ = true;
    const int fill = fillColumn();
    for (int col = 0; col < model()->columnCount(); ++col)
        horizontalHeader()->setSectionResizeMode(col, col == fill ? QHeaderView::Stretch : QHeaderView::Interactive);
    applying_ = wasApplying;
}

void SubtitleTableView::applyColumnOrder() {
    QHeaderView *h = horizontalHeader();
    int target = 0;
    for (int real : AutoSaveOptions::getColumnOrder()) {
        const int logical = SubtitleTableModel::realToVisible(real);
        if (logical < 0 || logical >= h->count()) continue;   // hidden
        if (h->visualIndex(logical) != target) h->moveSection(h->visualIndex(logical), target);
        ++target;
    }
}

void SubtitleTableView::storeColumnOrder() {
    QHeaderView *h = horizontalHeader();
    QList<int> onScreen;
    for (int v = 0; v < h->count(); ++v) onScreen.append(SubtitleTableModel::visibleToReal(h->logicalIndex(v)));
    // The shown columns take their new screen order; hidden ones keep their places.
    QList<int> order = AutoSaveOptions::getColumnOrder();
    int next = 0;
    for (int &real : order)
        if (onScreen.contains(real)) real = onScreen.value(next++);
    AutoSaveOptions::setColumnOrder(order);
}

QList<int> SubtitleTableView::currentColumns() const {
    QList<int> reals;
    if (!model()) return reals;
    for (int vis = 0; vis < model()->columnCount(); ++vis) reals.append(SubtitleTableModel::visibleToReal(vis));
    return reals;
}

int SubtitleTableView::contentWidth(int real) const {
    QString sample;
    switch (real) {
        case SubtitleTableModel::ColIndex: sample = QStringLiteral("99999"); break;
        case SubtitleTableModel::ColStart:
        case SubtitleTableModel::ColEnd:
        case SubtitleTableModel::ColDuration: sample = QStringLiteral("00:00:00,000"); break;
        case SubtitleTableModel::ColCpm: sample = QStringLiteral("9999"); break;
        case SubtitleTableModel::ColCps: sample = QStringLiteral("99.9"); break;
        default: return -1;
    }
    const int cellMargin = 2 * (style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, this) + 1);
    const int cell = fontMetrics().horizontalAdvance(sample) + cellMargin + 8;
    const int headerMargin = 2 * style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, horizontalHeader());
    const int header = horizontalHeader()->fontMetrics().horizontalAdvance(Subtitles::columnNames().value(real)) + headerMargin + 8;
    return std::max(cell, header);
}

// Columns with a fixed kind of content (index, times, rates) take the width of
// that content when the stored one cannot be right: narrower clips every value,
// more than twice as wide is a width that belonged to another column (stored
// while the columns were being shown or hidden) and pushed the Subtitle column
// off screen.
void SubtitleTableView::applyColumnWidths() {
    if (!model()) return;
    applying_ = true;
    applyColumnOrder();
    updateFillColumn();
    QList<int> widths = AutoSaveOptions::getColumnWidths();
    const int fill = fillColumn();
    bool repaired = false;
    for (int vis = 0; vis < model()->columnCount(); ++vis) {
        const int real = SubtitleTableModel::visibleToReal(vis);
        int w = widths.value(real, 50);
        const int content = contentWidth(real);
        if (content > 0 && (w < content || w > 2 * content)) {
            w = content;
            widths[real] = w;
            repaired = true;
        }
        w = std::max(std::min(w, MAX_COLUMN_WIDTH), MIN_COLUMN_WIDTH);
        if (vis != fill)
            setColumnWidth(vis, w);
    }
    shownColumns_ = currentColumns();
    if (repaired) AutoSaveOptions::setColumnWidth(widths);
    applying_ = false;
}

void SubtitleTableView::storeColumnWidths() {
    if (!model()) return;
    // Between a column being shown or hidden and the widths being applied again
    // the header sections still belong to the previous set of columns.
    if (currentColumns() != shownColumns_) return;
    QList<int> widths = AutoSaveOptions::getColumnWidths();
    // The fill column's width is not a user choice.
    const int fill = fillColumn();
    for (int vis = 0; vis < model()->columnCount(); ++vis)
        if (vis != fill) widths[SubtitleTableModel::visibleToReal(vis)] = columnWidth(vis);
    AutoSaveOptions::setColumnWidth(widths);
    emit columnWidthsChanged();
}

void SubtitleTableView::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void SubtitleTableView::dragMoveEvent(QDragMoveEvent *e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void SubtitleTableView::dropEvent(QDropEvent *e) {
    const QStringList paths = DroppedFiles::paths(e->mimeData());
    if (!paths.isEmpty()) {
        e->acceptProposedAction();
        emit filesDropped(paths);
    }
}

// A right press keeps the selection (the popup acts on it), as the Java table.
// Home/End and Ctrl+Home/Ctrl+End (also Cmd+Up/Cmd+Down on macOS) go to the
// first/last row, as in other tables. QTableView takes Home/End to the first or
// last column of the row, which with whole-row selection does nothing visible,
// and with Ctrl it moves only the current cell, leaving the selection behind.
// So all of them go on as a plain Home/End (Shift kept, to extend the
// selection), which moveCursor takes to the first/last row.
void SubtitleTableView::keyPressEvent(QKeyEvent *e) {
    const Qt::KeyboardModifiers mods = e->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier);
    int key = e->key();
    if (SystemDependent::isMacOS() && mods == Qt::ControlModifier && (key == Qt::Key_Up || key == Qt::Key_Down))
        key = key == Qt::Key_Up ? Qt::Key_Home : Qt::Key_End;
    else if (!((key == Qt::Key_Home || key == Qt::Key_End) && (mods == Qt::NoModifier || mods == Qt::ControlModifier))) {
        QTableView::keyPressEvent(e);
        return;
    }
    QKeyEvent plain(QEvent::KeyPress, key, e->modifiers() & Qt::ShiftModifier);
    QTableView::keyPressEvent(&plain);
    e->setAccepted(plain.isAccepted());
}

QModelIndex SubtitleTableView::moveCursor(CursorAction action, Qt::KeyboardModifiers modifiers) {
    if ((action == MoveHome || action == MoveEnd) && model() && model()->rowCount() > 0) {
        const int column = std::max(0, currentIndex().column());
        return model()->index(action == MoveHome ? 0 : model()->rowCount() - 1, column);
    }
    return QTableView::moveCursor(action, modifiers);
}

void SubtitleTableView::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::RightButton) {
        e->accept();
        return;
    }
    const QModelIndex idx = indexAt(e->position().toPoint());
    const bool reclick = e->button() == Qt::LeftButton && e->modifiers() == Qt::NoModifier && idx.isValid() &&
                         selectedRows() == QList<int>{idx.row()};
    QTableView::mousePressEvent(e);
    if (reclick && selectedRows() == QList<int>{idx.row()}) emit selectedRowClicked(idx.row());
}
