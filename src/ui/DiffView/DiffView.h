//
//          Copyright (c) 2016, Scientific Toolworks, Inc.
//
// This software is licensed under the MIT License. The LICENSE.md file
// describes the conditions under which this software may be distributed.
//
// Author: Jason Haslam
//

#ifndef DIFFVIEW_H
#define DIFFVIEW_H

#include "../FindWidget.h"
#include "editor/TextEditor.h"
#include "git/Commit.h"
#include "git/Diff.h"
#include "git/Index.h"
#include "host/Account.h"
#include "plugins/Plugin.h"
#include "app/Application.h"
#include "app/Theme.h"
#include <QMap>
#include <QHash>
#include <QPointer>
#include <QScrollArea>
#include <QSet>
#include <QTimer>

class QCheckBox;
class QVBoxLayout;
class FileWidget;
class DiffTreeModel;

namespace DiffViewStyle {
const int kIndent = 2;
const int kArrowWidth = 20;
const int kArrowMargin = 6;
const QString kHunkFmt = "<h4>%1</h4>";

const QString kStyleSheet = "DiffView {"
                            "  border-image: url(:/sunken.png) 4 4 4 4;"
                            "  border-left-width: 4;"
                            "  border-top-width: 4;"
                            "  padding-left: -4;"
                            "  padding-top: -4"
                            "}"
                            "DiffView FileWidget {"
                            "  background-clip: content;"
                            "  border-image: url(:/shadow.png) 8 8 8 8;"
                            "  border-width: 8;"
                            "  padding-left: -2;"
                            "  padding-top: -2"
                            "}";

const QString kButtonStyleFmt = "QToolButton {"
                                "  background: %1"
                                "}"
                                "QToolButton:pressed {"
                                "  background: %2"
                                "}";

const QDir::Filters kFilters =
    QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot;

const QUrl::FormattingOptions kUrlFormat = QUrl::PreferLocalFile |
                                           QUrl::StripTrailingSlash |
                                           QUrl::NormalizePathSegments;
} // namespace DiffViewStyle

struct Annotation {
  QString text;
  QByteArray styles;
};

class DiffView : public QScrollArea, public EditorProvider {
  Q_OBJECT

public:
  DiffView(const git::Repository &repo, QWidget *parent = nullptr);
  virtual ~DiffView();

  // Creates the widget of the selected file at the given index, if needed.
  QWidget *file(int index);

  void setDiff(const git::Diff &diff);

  bool scrollToFile(int index);

  /*!
   * \brief updateFiles
   * Call this function to update the visible diff files.
   * It fetches the files then from the diffTreeModel and the selection model.
   * Every file gets a placeholder, which is replaced by the file's widget
   * once it becomes visible.
   */
  void updateFiles();

  const QList<PluginRef> &plugins() const { return mPlugins; }
  const Account::CommitComments &comments() const { return mComments; }

  /*!
   * Returns the editors that have been created so far. Hunk editors are only
   * created once they become visible.
   */
  QList<TextEditor *> editors() override;
  void ensureVisible(TextEditor *editor, int pos) override;

  // Searches the patches instead of the editors, so that only the editor
  // showing the current match needs to be created.
  bool hasOwnSearch() const override { return true; }
  int searchAll(const QString &text) override;
  void searchNext(const QString &text, bool forward, bool advance,
                  bool indicator) override;
  void clearSearch() override;

  // Highlights the current search in an editor that was loaded afterwards.
  void applySearchHighlight(TextEditor *editor);

  // Approximate height of a not yet created hunk editor.
  int placeholderHeight(int lines);

  // Releases the editors and files far outside the viewport soon.
  void scheduleEditorRelease();
  /*!
   * Enables/disables showing diffs
   * \brief enable
   * \param enable
   */
  void enable(bool enable);

  /*!
   * \brief Set whether or not to show a spinner. This is useful to indicate
   * waiting for slow-content to arrive
   * \param loading Indicator whether we wait for something to load
   */
  void setLoading(bool loading);

  void setModel(DiffTreeModel *model);
  void diffTreeModelDataChanged(const QModelIndex &topLeft,
                                const QModelIndex &bottomRight,
                                const QVector<int> &roles);
  void moveHalfPageDown();
  void moveHalfPageUp();
  void moveRelative(int pixelsDown);

signals:
  void diagnosticAdded(TextEditor::DiagnosticKind kind);
  /*!
   * Emitted when in one of the FileWidgets the stageState was changed
   * \brief fileStageStateChanged
   * \param state
   */
  void fileStageStateChanged(git::Index::StagedState state);
  // The number of search matches changed without a new search.
  void searchMatchesChanged(int matches);

protected:
  void dropEvent(QDropEvent *event) override;
  void dragEnterEvent(QDragEnterEvent *event) override;
  void paintEvent(QPaintEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void showEvent(QShowEvent *event) override;

private:
  struct SearchMatch {
    int file; // Index into the selected files.
    int hunk;
    int pos; // Byte offset in the hunk editor.
    int length;
  };

  const QList<QModelIndex> &selectedFileIndices() const;
  void indexChanged(const QStringList &paths);
  void loadStagedPatches();

  // Replaces all files with placeholders for the current selection.
  void rebuildFiles();
  void clearFiles();
  QWidget *fileSlot(int index) const;
  FileWidget *loadFile(int index);
  void releaseFile(int index);
  QWidget *createFilePlaceholder(int height);
  int estimatedFileHeight();
  // Creates the files and hunks around the viewport.
  void updateVisibleFiles();
  void scheduleVisibleFilesUpdate();
  void updateCommentWidget();

  void findMatches(const QString &text);
  void refreshSearch(int file);
  QList<QString> hunkTexts(int file, const git::Repository &repo) const;
  void showMatch(const SearchMatch &match, bool indicator);
  int createVisibleEditors();
  void releaseHidden();
  void scrollToMatch(QPointer<TextEditor> editor, int pos, int pass, int lastY);
  void resetSearch();

  git::Diff mDiff;
  QMap<QString, int> mStagedPatches;
  git::Diff mStagedDiff;
  // The index changed for a file without a widget.
  bool mStagedPatchesStale{false};

  // One entry per selected file. Files without a widget have a placeholder.
  QList<FileWidget *> mFiles;
  QList<QWidget *> mFilePlaceholders;
  // Whether the placeholder has the height of the released file, instead of
  // an estimate.
  QList<bool> mExactPlaceholders;
  // Large diffs that were loaded on request, so they are loaded again.
  QSet<int> mLargeDiffsLoaded;
  // Sum and number of file heights, to estimate the ones not loaded yet.
  qint64 mFileHeightSum{0};
  int mFileHeightCount{0};
  int mPlaceholderEstimate{0};
  bool mUpdatingFiles{false};
  QTimer mVisibleFilesTimer;
  QPointer<QWidget> mCommentWidget;

  QList<PluginRef> mPlugins;
  Account::CommitComments mComments;

  bool mEnabled{true};
  DiffTreeModel *mDiffTreeModel{nullptr};
  QWidget *mParent{nullptr};
  QVBoxLayout *mFileWidgetLayout{nullptr};

  float mLoadingFadein = 0;
  int mProgress{0};
  QTimer mTimer;

  // Cached, because it's needed for every fetch.
  mutable QList<QModelIndex> mSelectedFiles;
  mutable bool mSelectedFilesValid{false};

  QString mSearchText;
  bool mSearchHighlight{false};
  QList<SearchMatch> mMatches;
  int mCurrentMatch{-1};
  QPointer<TextEditor> mCurrentMatchEditor;
  // Hunk texts by file and hunk index. Kept while the search is active.
  QHash<int, QList<QString>> mSearchTexts;

  TextEditor *mProbe{nullptr};
  int mPlaceholderBase{-1};
  int mPlaceholderLineHeight{0};
  QTimer mReleaseTimer;
};

#endif
