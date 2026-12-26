/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <optional>

#include <QList>
#include <QSet>
#include <QString>
#include <memory>

#include "core/subs/Subtitles.h"

// One undo step: a document snapshot with a label. Port of `UndoEntry`.
// The snapshot holds immutable copies of the entries; an entry equal to one
// of the neighbouring snapshot (sharedWith) is that same copy, so a step
// costs only what it changed and the entry pointers.
class UndoEntry {
public:
    UndoEntry(const Subtitles &subs, const QString &name) : name_(name) { capture(subs); }
    QString getName() const { return name_; }
    // A live document of the snapshot (its own entries and styles).
    std::unique_ptr<Subtitles> restore() const;
    // The snapshot becomes `subs`, sharing the unchanged entries with the
    // snapshot it replaces (the same entry serves as undo and redo record).
    void capture(const Subtitles &subs);
    // Entries equal to those of `other` become the same copies.
    void shareWith(const UndoEntry &other);
    // Distinct entry copies held (the memory a step costs).
    void collectEntries(QSet<const SubEntry *> &into) const;
    // The rows selected along with the snapshot: undoing an insertion selects
    // the row the insertion was made from, not whatever row took its index.
    const std::optional<QList<int>> &selection() const { return selection_; }
    void setSelection(const QList<int> &rows) { selection_ = rows; }

private:
    using Entries = QList<std::shared_ptr<const SubEntry>>;
    static void share(Entries &mine, const Entries &reference);
    QString name_;
    std::unique_ptr<Subtitles> shell_;   // styles, metadata and file, without entries
    Entries entries_;
    std::optional<QList<int>> selection_;
};

// What the undo list needs from its window. Port of the JubFrame calls made
// by `UndoList`.
class UndoHost {
public:
    virtual ~UndoHost() = default;
    // null text → disabled with the plain "Undo"/"Redo" label.
    virtual void setDoText(const QString &text, bool isUndo) = 0;
    virtual void resetUndoMark() = 0;
    virtual void setUnsaved(bool unsaved) = 0;
    // The first edit: the bytes the document was read from are no longer its content.
    virtual void releaseLoadedBytes() = 0;
    virtual void showInfo() = 0;
    // Install `subs` as the window's document, returning the previous one.
    virtual std::unique_ptr<Subtitles> swapSubtitles(std::unique_ptr<Subtitles> subs) = 0;
    virtual void setSelectedRows(const QList<int> &rows, bool updateVisuals) = 0;
    virtual QList<int> selectedRows() const { return {}; }
};

// Unlimited undo/redo stacks of document snapshots, neighbours sharing
// their unchanged entries. Port of `UndoList`.
class UndoList {
public:
    explicit UndoList(UndoHost *host) : host_(host) {}

    void addUndo(std::unique_ptr<UndoEntry> entry);
    void addUndo(const Subtitles &subs, const QString &name) { addUndo(std::make_unique<UndoEntry>(subs, name)); }
    // Apply the top of the undo (isUndo) or redo stack.
    void applyDoCommand(bool isUndo, const QList<int> &selectedRows);
    void setSaveMark();
    void invalidateSaveMark();
    int size() const { return undo_.size(); }
    bool canUndo() const { return !undo_.isEmpty(); }
    bool canRedo() const { return !redo_.isEmpty(); }
    QString undoName() const { return undo_.isEmpty() ? QString() : undo_.last()->getName(); }
    QString redoName() const { return redo_.isEmpty() ? QString() : redo_.last()->getName(); }
    // Distinct entry copies held by both stacks.
    int storedEntryCount() const;

private:
    UndoHost *host_;
    QList<std::shared_ptr<UndoEntry>> undo_;
    QList<std::shared_ptr<UndoEntry>> redo_;
    int unsavedPos_ = 0;
};
