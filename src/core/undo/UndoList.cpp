/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "core/undo/UndoList.h"

#include <QMultiHash>

std::unique_ptr<Subtitles> UndoEntry::restore() const {
    std::unique_ptr<Subtitles> subs = shell_->copyWithoutEntries();
    QList<SubEntryPtr> list;
    list.reserve(entries_.size());
    for (const auto &e : entries_) {
        auto copy = std::make_shared<SubEntry>(*e);
        if (copy->getStyle()) copy->setStyle(subs->getStyleList().getStyleByName(e->getStyle()->getName()));
        list.append(copy);
    }
    subs->setSublist(list);
    return subs;
}

void UndoEntry::capture(const Subtitles &subs) {
    std::unique_ptr<Subtitles> shell = subs.copyWithoutEntries();
    Entries entries;
    entries.reserve(subs.size());
    // Linked to the snapshot's own styles: the document's may change later.
    for (const SubEntryPtr &e : subs.entries()) {
        auto copy = std::make_shared<SubEntry>(*e);
        if (copy->getStyle()) copy->setStyle(shell->getStyleList().getStyleByName(e->getStyle()->getName()));
        entries.append(std::move(copy));
    }
    share(entries, entries_);
    shell_ = std::move(shell);
    entries_ = std::move(entries);
}

void UndoEntry::shareWith(const UndoEntry &other) { share(entries_, other.entries_); }

void UndoEntry::share(Entries &mine, const Entries &reference) {
    if (reference.isEmpty() || mine.isEmpty()) return;
    const auto key = [](const SubEntry &e) {
        return qHashMulti(0, e.getStartTime().getMillis(), e.getFinishTime().getMillis(), e.getText());
    };
    QMultiHash<size_t, int> byKey;
    byKey.reserve(reference.size());
    for (int i = 0; i < reference.size(); ++i) byKey.insert(key(*reference[i]), i);
    for (auto &e : mine) {
        for (auto it = byKey.constFind(key(*e)); it != byKey.constEnd() && it.key() == key(*e); ++it) {
            const auto &candidate = reference[it.value()];
            if (candidate == e || candidate->sameContent(*e)) {
                e = candidate;
                break;
            }
        }
    }
}

void UndoEntry::collectEntries(QSet<const SubEntry *> &into) const {
    for (const auto &e : entries_) into.insert(e.get());
}

int UndoList::storedEntryCount() const {
    QSet<const SubEntry *> all;
    for (const auto &e : undo_) e->collectEntries(all);
    for (const auto &e : redo_) e->collectEntries(all);
    return int(all.size());
}

void UndoList::addUndo(std::unique_ptr<UndoEntry> entry) {
    if (!entry)
        return;
    if (!undo_.isEmpty()) entry->shareWith(*undo_.last());
    if (!entry->selection()) entry->setSelection(host_->selectedRows());   // recorded before the edit changes it
    undo_.append(std::shared_ptr<UndoEntry>(std::move(entry)));
    host_->setDoText(undo_.last()->getName(), true);
    redo_.clear();
    host_->setDoText(QString(), false);
    host_->resetUndoMark();
    host_->setUnsaved(true);
    host_->autoHideEncodingBar();  // first edit: drop the transient encoding bar and its byte buffer
    host_->showInfo();
}

void UndoList::applyDoCommand(bool isUndo, const QList<int> &selectedRows) {
    QList<std::shared_ptr<UndoEntry>> &source = isUndo ? undo_ : redo_;
    QList<std::shared_ptr<UndoEntry>> &dest = isUndo ? redo_ : undo_;
    if (source.isEmpty())
        return;
    std::shared_ptr<UndoEntry> entry = source.takeLast();
    dest.append(entry);
    host_->setDoText(source.isEmpty() ? QString() : source.last()->getName(), isUndo);
    host_->setDoText(entry->getName(), !isUndo);
    host_->setUnsaved(undo_.size() != unsavedPos_);
    // Swap the window document with the snapshot.
    std::unique_ptr<Subtitles> restored = entry->restore();
    std::unique_ptr<Subtitles> current = host_->swapSubtitles(std::make_unique<Subtitles>());
    const QList<int> rows = entry->selection().value_or(selectedRows);
    entry->capture(*current);
    entry->setSelection(selectedRows);
    host_->swapSubtitles(std::move(restored));
    host_->setSelectedRows(rows, true);
}

void UndoList::setSaveMark() {
    unsavedPos_ = undo_.size();
    // The next edit of the subtitle being typed in starts a new undo step, or after a
    // save the document would stay marked saved while that subtitle changes.
    host_->resetUndoMark();
    host_->setUnsaved(false);
}

void UndoList::invalidateSaveMark() {
    unsavedPos_ = -1;
    host_->setUnsaved(true);
}
