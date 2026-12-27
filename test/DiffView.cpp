#include "Test.h"
#include "conf/Settings.h"
#include "ui/DoubleTreeWidget.h"
#include "ui/BlameEditor.h"
#include "ui/MainWindow.h"
#include "ui/RepoView.h"
#include "ui/TreeView.h"
#include "ui/DiffView/DiffView.h"
#include "ui/DiffView/FileWidget.h"
#include "ui/DiffView/HunkWidget.h"

#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollBar>
#include <QStackedWidget>
#include <QToolButton>

#ifdef __GLIBC__
#include <limits>
#include <malloc.h>
#endif

using namespace Test;
using namespace QTest;

namespace {

// Far more hunks than fit in the viewport, so lazy loading has to stop early.
const int kHunkCount = 60;

QMap<QString, QString> contents(bool manyFiles, const QString &state) {
  QMap<QString, QString> files;
  if (manyFiles) {
    for (int i = 0; i < kHunkCount; ++i) {
      QString name = QString("files/file%1.txt").arg(i, 3, 10, QChar('0'));
      files.insert(name, state + "\n");
    }
    return files;
  }

  // Enough unchanged lines between the edits to keep each one in its own hunk.
  QString text;
  for (int i = 0; i < kHunkCount; ++i) {
    for (int j = 0; j < 10; ++j)
      text += QString("line %1.%2\n").arg(i).arg(j);
    text += QString("%1 %2\n").arg(state).arg(i);
  }
  files.insert("files/hunks.txt", text);
  return files;
}

bool writeFiles(const QDir &workdir, const QMap<QString, QString> &files) {
  for (auto it = files.begin(); it != files.end(); ++it) {
    QFile file(workdir.filePath(it.key()));
    if (!file.open(QFile::WriteOnly | QFile::Truncate))
      return false;
    file.write(it.value().toUtf8());
  }
  return true;
}

int runGit(const QDir &workdir, const QStringList &args) {
  QProcess process;
  process.setWorkingDirectory(workdir.path());
  process.start(GIT_EXECUTABLE, QStringList{"-c", "user.name=Test", "-c",
                                            "user.email=test@example.com"} +
                                    args);
  if (!process.waitForFinished() ||
      process.exitStatus() != QProcess::NormalExit)
    return -1;
  return process.exitCode();
}

FindWidget *openDiffFind(RepoView *repoView, DiffView *diffView) {
  FindWidget::setText(QString());
  repoView->find();
  return diffView->parentWidget()->findChild<FindWidget *>();
}

} // namespace

class TestDiffView : public QObject {
  Q_OBJECT

private slots:
  void viewButtonsTrackDisplayedView();
  void findsInSelectedDiffAndBlame();
  void searchingMissingTextDoesNotLoadAllHunks();
  void jumpingToMatchCreatesOnlyVisibleEditors();
  void searchFindsTextOfLargeDiffAfterLoading();
  void searchSkipsDiscardedSideOfResolvedConflict();
  void scrollingReleasesEditorsOutOfView();
  void releasedEditorKeepsStagedHunk();
  void hunksDoNotRetainMemory();
  void scrollRangeIsStableWhileScrolling();
  void draggingToEndOfLargeFileStaysThere();
  void unsavedFileResolutionSurvivesScrolling();
  void loadsUntilScrollbarVisible_data();
  void loadsUntilScrollbarVisible();
};

void TestDiffView::viewButtonsTrackDisplayedView() {
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(writeFiles(workdir, {{"file.txt", "before\n"}}));
  repo->index().setStaged({"file.txt"}, true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, {{"file.txt", "after\n"}}));
  repo->index().setStaged({"file.txt"}, true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();

  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_VERIFY_WITH_TIMEOUT(tree->model()->rowCount() > 0, 10000);
  QModelIndex file = tree->model()->index(0, 0);
  QVERIFY(file.isValid());
  tree->selectionModel()->select(file, QItemSelectionModel::ClearAndSelect);

  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  auto stack =
      qobject_cast<QStackedWidget *>(diffView->parentWidget()->parentWidget());
  QVERIFY(stack);
  QPushButton *diffButton = nullptr;
  QPushButton *blameButton = nullptr;
  for (auto button : doubleTree->findChildren<QPushButton *>()) {
    if (button->text() == DoubleTreeWidget::tr("Diff"))
      diffButton = button;
    else if (button->text() == DoubleTreeWidget::tr("Blame"))
      blameButton = button;
  }
  QVERIFY(diffButton);
  QVERIFY(blameButton);
  QVERIFY(diffButton->isChecked());
  QVERIFY(!blameButton->isChecked());
  QCOMPARE(stack->currentWidget(), diffView->parentWidget());
  QCOMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);

  blameButton->click();
  QVERIFY(blameButton->isChecked());
  QVERIFY(!diffButton->isChecked());
  QVERIFY(stack->currentWidget() != diffView->parentWidget());
  QCOMPARE(tree->selectionMode(), QAbstractItemView::SingleSelection);

  diffButton->click();
  QVERIFY(diffButton->isChecked());
  QVERIFY(!blameButton->isChecked());
  QCOMPARE(stack->currentWidget(), diffView->parentWidget());
  QCOMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);
}

void TestDiffView::findsInSelectedDiffAndBlame() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));
  auto before = contents(true, "before");
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));
  auto after = contents(true, "after");
  after["files/file054.txt"] = "unique-search-target\n";
  after["files/file055.txt"] = "unique-search-target\n";
  QVERIFY(writeFiles(workdir, after));
  repo->index().setStaged(after.keys(), true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(repoView->diff().isValid() &&
                               !repoView->diff().isStatusDiff(),
                           10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  QModelIndex folder = tree->model()->index(0, 0);
  tree->selectionModel()->select(folder, QItemSelectionModel::ClearAndSelect);

  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  QVERIFY(diffView->editors().size() < kHunkCount);
  auto diffFind = diffView->parentWidget()->findChild<FindWidget *>();
  QVERIFY(diffFind);
  FindWidget::setText(QString());
  window.activateWindow();
  tree->setFocus();
  QTest::keyClick(tree, Qt::Key_F, Qt::ControlModifier);
  QTRY_VERIFY(diffFind->isVisible());
  auto field = diffFind->findChild<QLineEdit *>();
  QVERIFY(field);
  field->setText("unique-search-target");
  // Only the editors that are shown are created, not one for every hunk.
  QVERIFY(diffView->editors().size() < kHunkCount);
  int matches = 0;
  TextEditor *matchedEditor = nullptr;
  for (TextEditor *editor : diffView->editors()) {
    if (editor->getSelText() == "unique-search-target") {
      matchedEditor = editor;
      ++matches;
    }
  }
  QCOMPARE(matches, 1);
  QVERIFY(matchedEditor);
  QTRY_VERIFY(diffView->verticalScrollBar()->value() > 0);

  repoView->findNext();
  TextEditor *nextEditor = nullptr;
  for (TextEditor *editor : diffView->editors()) {
    if (editor->getSelText() == "unique-search-target")
      nextEditor = editor;
  }
  QVERIFY(nextEditor);
  QVERIFY(nextEditor != matchedEditor);
  repoView->findPrevious();
  QCOMPARE(matchedEditor->getSelText(), QString("unique-search-target"));

  field->setText("text-not-in-any-hunk");
  repoView->findNext();
  repoView->findPrevious();

  auto buttons = doubleTree->findChildren<QPushButton *>();
  QPushButton *blameButton = nullptr;
  for (QPushButton *button : buttons) {
    if (button->text() == DoubleTreeWidget::tr("Blame"))
      blameButton = button;
  }
  QVERIFY(blameButton);
  tree->expandAll();
  QModelIndex file = tree->model()->index(55, 0, folder);
  QVERIFY(file.isValid());
  tree->selectionModel()->select(file, QItemSelectionModel::ClearAndSelect);
  blameButton->click();
  repoView->find();
  auto blameEditor = doubleTree->findChild<BlameEditor *>();
  QVERIFY(blameEditor);
  auto blameFind = blameEditor->findChild<FindWidget *>();
  QVERIFY(blameFind);
  QVERIFY(blameFind->isVisible());
  auto blameField = blameFind->findChild<QLineEdit *>();
  QVERIFY(blameField);
  blameField->setText("unique-search-target");
  auto editor = blameEditor->findChild<TextEditor *>();
  QVERIFY(editor);
  QCOMPARE(editor->getSelText(), QString("unique-search-target"));
}

void TestDiffView::searchingMissingTextDoesNotLoadAllHunks() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));
  auto before = contents(false, "before");
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, contents(false, "after")));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && !repoView->diff().isStatusDiff(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  QModelIndex folder = tree->model()->index(0, 0);
  tree->selectionModel()->select(folder, QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  QTRY_VERIFY(!diffView->widget()->findChildren<HunkWidget *>().isEmpty());
  FindWidget::setText(QString());
  repoView->find();
  auto find = diffView->parentWidget()->findChild<FindWidget *>();
  QVERIFY(find);
  auto field = find->findChild<QLineEdit *>();
  QVERIFY(field);
  field->setText("no-such-string-in-this-diff");
  QVERIFY2(diffView->widget()->findChildren<HunkWidget *>().size() < kHunkCount,
           "Searching for absent text must not instantiate every hunk");
}

void TestDiffView::jumpingToMatchCreatesOnlyVisibleEditors() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));
  auto before = contents(false, "before");
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));
  auto after = contents(false, "after");
  QString &text = after["files/hunks.txt"];
  QVERIFY(text.contains("after 55\n"));
  text.replace("after 55\n", "unique-search-target\n");
  QVERIFY(writeFiles(workdir, after));
  repo->index().setStaged(after.keys(), true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && !repoView->diff().isStatusDiff(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  QModelIndex folder = tree->model()->index(0, 0);
  tree->selectionModel()->select(folder, QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  QTRY_VERIFY(!diffView->editors().isEmpty());

  FindWidget::setText(QString());
  repoView->find();
  auto find = diffView->parentWidget()->findChild<FindWidget *>();
  QVERIFY(find);
  auto field = find->findChild<QLineEdit *>();
  QVERIFY(field);
  field->setText("unique-search-target");

  // The hunks before the match exist, but only the visible ones have editors.
  QVERIFY(diffView->widget()->findChildren<HunkWidget *>().size() > 55);
  TextEditor *matched = nullptr;
  for (TextEditor *editor : diffView->editors()) {
    if (editor->getSelText() == "unique-search-target")
      matched = editor;
  }
  QVERIFY(matched);
  QTRY_VERIFY(diffView->verticalScrollBar()->value() > 0);
  QVERIFY2(diffView->editors().size() < kHunkCount / 2,
           "Hunks that were skipped over must not create editors");

  // The match ends up inside the viewport.
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  auto matchY = [&] {
    return matched
        ->mapTo(diffView->widget(), QPoint(0, matched->pointYFromPosition(
                                                  matched->selectionStart())))
        .y();
  };
  auto inView = [&] {
    int y = matchY();
    return y >= scrollBar->value() &&
           y < scrollBar->value() + diffView->viewport()->height();
  };
  QTRY_VERIFY2(inView(),
               qPrintable(QString("y=%1 value=%2 max=%3 viewport=%4 widget=%5")
                              .arg(matchY())
                              .arg(scrollBar->value())
                              .arg(scrollBar->maximum())
                              .arg(diffView->viewport()->height())
                              .arg(diffView->widget()->height())));
}

void TestDiffView::searchFindsTextOfLargeDiffAfterLoading() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();

  // Enough changed lines to hide the diff behind the "Load Diff" notice.
  QString before, after;
  for (int i = 0; i < 5001; ++i) {
    before += QString("line %1\n").arg(i);
    after += i == 2500 ? QString("unique-search-target\n")
                       : QString("changed %1\n").arg(i);
  }
  QVERIFY(writeFiles(workdir, {{"large.txt", before}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, {{"large.txt", after}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && !repoView->diff().isStatusDiff(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);

  QPushButton *load = nullptr;
  QTRY_VERIFY([&] {
    for (QPushButton *button :
         diffView->widget()->findChildren<QPushButton *>()) {
      if (button->text() == FileWidget::tr("Load Diff"))
        load = button;
    }
    return load != nullptr;
  }());

  FindWidget *find = openDiffFind(repoView, diffView);
  QVERIFY(find);
  auto field = find->findChild<QLineEdit *>();
  auto hits = find->findChild<QLabel *>();
  QVERIFY(field);
  QVERIFY(hits);
  field->setText("unique-search-target");
  QCOMPARE(hits->text(), FindWidget::tr("Not found"));

  // Loading the diff while searching makes its text searchable.
  load->click();
  QCOMPARE(hits->text(), FindWidget::tr("%1 match").arg(1));
  repoView->findNext();
  TextEditor *matched = nullptr;
  for (TextEditor *editor : diffView->editors()) {
    if (editor->getSelText() == "unique-search-target")
      matched = editor;
  }
  QVERIFY(matched);
}

void TestDiffView::searchSkipsDiscardedSideOfResolvedConflict() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  auto write = [&](const QString &line) {
    return writeFiles(workdir,
                      {{"test.txt", "context-a\n" + line + "\ncontext-b\n"}});
  };

  QVERIFY(write("base"));
  QCOMPARE(runGit(workdir, {"add", "test.txt"}), 0);
  QCOMPARE(runGit(workdir, {"commit", "-q", "-m", "base"}), 0);
  QCOMPARE(runGit(workdir, {"checkout", "-q", "-b", "other"}), 0);
  QVERIFY(write("theirs-line"));
  QCOMPARE(runGit(workdir, {"commit", "-q", "-am", "theirs"}), 0);
  QCOMPARE(runGit(workdir, {"checkout", "-q", "-"}), 0);
  QVERIFY(write("ours-line"));
  QCOMPARE(runGit(workdir, {"commit", "-q", "-am", "ours"}), 0);
  // Fails because of the conflict.
  QVERIFY(runGit(workdir, {"merge", "-q", "other"}) > 0);

  git::Repository conflicted = git::Repository::open(workdir.path());
  QVERIFY(conflicted.isValid());
  MainWindow window(conflicted);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && repoView->diff().isConflicted(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_VERIFY_WITH_TIMEOUT(tree->model()->rowCount() > 0, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);

  QToolButton *ours = nullptr;
  QTRY_VERIFY((ours = diffView->widget()->findChild<QToolButton *>(
                   "ConflictOurs")) != nullptr);
  ours->click();

  FindWidget *find = openDiffFind(repoView, diffView);
  QVERIFY(find);
  auto field = find->findChild<QLineEdit *>();
  auto hits = find->findChild<QLabel *>();
  QVERIFY(field);
  QVERIFY(hits);

  // The editor no longer shows their side.
  field->setText("theirs-line");
  QCOMPARE(hits->text(), FindWidget::tr("Not found"));

  // Text after the removed lines is still found at the right position.
  field->setText("context-b");
  QCOMPARE(hits->text(), FindWidget::tr("%1 match").arg(1));
  TextEditor *matched = nullptr;
  for (TextEditor *editor : diffView->editors()) {
    if (editor->getSelText() == "context-b")
      matched = editor;
  }
  QVERIFY(matched);
}

void TestDiffView::scrollingReleasesEditorsOutOfView() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));
  auto before = contents(false, "before");
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, contents(false, "after")));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && !repoView->diff().isStatusDiff(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  QTRY_VERIFY(!diffView->editors().isEmpty());

  // Scroll page by page through all hunks, so that each one is shown. More
  // hunks are loaded on the way, which extends the scroll range.
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  int value = 0;
  QTRY_VERIFY_WITH_TIMEOUT(
      [&] {
        scrollBar->setValue(value);
        value = qMin(value + scrollBar->pageStep(), scrollBar->maximum());
        int hunks = diffView->widget()->findChildren<HunkWidget *>().size();
        return hunks == kHunkCount &&
               scrollBar->value() == scrollBar->maximum();
      }(),
      20000);

  // Only the editors around the viewport remain.
  QTRY_VERIFY2(
      diffView->editors().size() < kHunkCount / 2,
      qPrintable(QString("%1 editors").arg(diffView->editors().size())));
  QVERIFY(!diffView->editors().isEmpty());
}

void TestDiffView::releasedEditorKeepsStagedHunk() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QString before = contents(false, "before").value("files/hunks.txt");
  QString after = contents(false, "after").value("files/hunks.txt");
  QVERIFY(writeFiles(workdir, {{"hunks.txt", before}}));
  repo->index().setStaged({"hunks.txt"}, true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, {{"hunks.txt", after}}));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);

  // The view may be rebuilt after the index changes, so look hunks up again.
  auto hunk = [&](int index) -> HunkWidget * {
    auto file = diffView->widget()->findChild<FileWidget *>();
    return file && file->hunks().size() > index ? file->hunks().at(index)
                                                : nullptr;
  };
  QTRY_VERIFY(hunk(0) && hunk(0)->hasEditor());

  // Stage the first hunk.
  hunk(0)->header()->check()->click();
  QTRY_VERIFY(repo->index().isStaged("hunks.txt") ==
              git::Index::PartiallyStaged);
  qWait(500);

  // Scroll away until its editor is released, then back.
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  QTRY_VERIFY(scrollBar->maximum() > 0);
  scrollBar->setValue(scrollBar->maximum());
  QTRY_VERIFY(hunk(0) && !hunk(0)->hasEditor());
  scrollBar->setValue(0);
  QTRY_VERIFY(hunk(0) && hunk(0)->hasEditor());

  QCOMPARE(hunk(0)->stageState(), git::Index::Staged);
  QCOMPARE(hunk(0)->header()->check()->checkState(), Qt::Checked);
  QVERIFY(hunk(1));
  QCOMPARE(hunk(1)->stageState(), git::Index::Unstaged);
}

void TestDiffView::hunksDoNotRetainMemory() {
#if !defined(__GLIBC__) || __GLIBC__ < 2 ||                                    \
    (__GLIBC__ == 2 && __GLIBC_MINOR__ < 33)
  QSKIP("Measuring the heap requires glibc's mallinfo2()");
#else
  const int hunkCount = 100;
  ScratchRepository repo;
  QDir workdir = repo->workdir();

  // A large file, so that keeping a copy of it per hunk would stand out.
  QString before, after;
  QString padding(200, 'x');
  for (int i = 0; i < hunkCount; ++i) {
    for (int j = 0; j < 10; ++j) {
      QString line = QString("line %1.%2 %3\n").arg(i).arg(j).arg(padding);
      before += line;
      after += line;
    }
    before += QString("before %1\n").arg(i);
    after += QString("after %1\n").arg(i);
  }
  QVERIFY(writeFiles(workdir, {{"large.txt", before}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, {{"large.txt", after}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("change"));

  git::Commit commit = repo->head().target();
  git::Diff diff = commit.diff();
  git::Patch patch = diff.patch(0);
  QCOMPARE(patch.count(), hunkCount);

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  DiffView diffView(repo, window.currentView());
  git::Patch staged;
  QWidget container;

  auto inUse = [] {
    struct mallinfo2 info = mallinfo2();
    return static_cast<qint64>(info.uordblks + info.hblkhd);
  };
  auto settle = [] {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
  };

  // Hunks without an editor must not hold on to the file contents.
  qint64 start = inUse();
  QList<HunkWidget *> hunks;
  for (int i = 0; i < hunkCount; ++i)
    hunks.append(new HunkWidget(&diffView, diff, patch, staged, i, false, false,
                                &container));
  settle();
  qint64 perHunk = (inUse() - start) / hunkCount;
  QVERIFY2(perHunk < before.size(),
           qPrintable(QString("%1 bytes per hunk for a file of %2 bytes")
                          .arg(perHunk)
                          .arg(before.size())));

  // Creating and releasing editors repeatedly must not accumulate memory.
  auto cycle = [&] {
    for (HunkWidget *hunk : hunks)
      hunk->editor();
    for (HunkWidget *hunk : hunks)
      hunk->releaseEditor();
    settle();
  };
  cycle();
  cycle();
  // A leak shows up in every cycle, unlike a container growing its capacity
  // once, so check the smallest growth of a cycle.
  qint64 growth = std::numeric_limits<qint64>::max();
  for (int i = 0; i < 4; ++i) {
    qint64 start = inUse();
    cycle();
    growth = qMin(growth, (inUse() - start) / hunkCount);
  }
  QVERIFY2(growth < 1000,
           qPrintable(QString("%1 bytes left per editor").arg(growth)));
#endif
}

void TestDiffView::scrollRangeIsStableWhileScrolling() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  const int fileCount = 200;
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));
  QMap<QString, QString> before, after;
  for (int i = 0; i < fileCount; ++i) {
    QString name = QString("files/file%1.txt").arg(i, 3, 10, QChar('0'));
    before.insert(name, "context\nbefore\ncontext\n");
    after.insert(name, "context\nafter\ncontext\n");
  }
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, after));

  // Show the uncommitted changes.
  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  auto files = [diffView] {
    return diffView->widget()->findChildren<FileWidget *>().size();
  };
  QTRY_VERIFY(files() > 0);
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  qWait(200);

  // Only the files around the viewport are created, but the scroll range
  // already covers all of them.
  int initialMaximum = scrollBar->maximum();
  QVERIFY2(files() < fileCount / 2, qPrintable(QString::number(files())));
  QVERIFY(initialMaximum > 0);

  // The range stays about the same while scrolling to the end.
  int minimum = initialMaximum;
  int maximum = initialMaximum;
  int value = 0;
  QTRY_VERIFY_WITH_TIMEOUT(
      [&] {
        scrollBar->setValue(value);
        value = qMin(value + scrollBar->pageStep(), scrollBar->maximum());
        minimum = qMin(minimum, scrollBar->maximum());
        maximum = qMax(maximum, scrollBar->maximum());
        return scrollBar->value() == scrollBar->maximum() &&
               value == scrollBar->maximum();
      }(),
      30000);
  QVERIFY2(maximum < initialMaximum * 1.1 && minimum > initialMaximum * 0.9,
           qPrintable(QString("initial %1, range %2 to %3")
                          .arg(initialMaximum)
                          .arg(minimum)
                          .arg(maximum)));

  // Files out of view are released while scrolling, not only after it.
  QVERIFY2(files() < fileCount / 2, qPrintable(QString::number(files())));

  // The last file is shown and the ones at the top were released.
  auto last = diffView->file(fileCount - 1);
  QVERIFY(last);
  QTRY_VERIFY2(files() < fileCount / 4, qPrintable(QString::number(files())));
}

void TestDiffView::draggingToEndOfLargeFileStaysThere() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  const int hunkCount = 300;
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QString before, after;
  for (int i = 0; i < hunkCount; ++i) {
    // Unchanged lines keep the changes in separate hunks.
    QString context;
    for (int j = 0; j < 10; ++j)
      context += QString("line %1.%2\n").arg(i).arg(j);
    before += context + QString("before %1\n").arg(i);
    after += context + QString("after %1\n").arg(i);
  }
  QVERIFY(writeFiles(workdir, {{"large.txt", before}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("initial"));
  QVERIFY(writeFiles(workdir, {{"large.txt", after}}));
  repo->index().setStaged({"large.txt"}, true);
  QVERIFY(repo->commit("change"));

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  repoView->selectFirstCommit();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && !repoView->diff().isStatusDiff(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_COMPARE_WITH_TIMEOUT(tree->model()->rowCount(), 1, 10000);
  tree->selectionModel()->select(tree->model()->index(0, 0),
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);
  QTRY_VERIFY(!diffView->editors().isEmpty());

  // Jump to the end, like dragging the scroll bar there.
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  scrollBar->setValue(scrollBar->maximum());
  auto hunks = [diffView] {
    return diffView->widget()->findChildren<HunkWidget *>().size();
  };
  QTRY_COMPARE_WITH_TIMEOUT(hunks(), hunkCount, 10000);
  qWait(500);

  // The view stays at the end while the hunks are created.
  int distance = scrollBar->maximum() - scrollBar->value();
  QVERIFY2(distance < diffView->viewport()->height(),
           qPrintable(QString("%1 pixels from the end, maximum %2")
                          .arg(distance)
                          .arg(scrollBar->maximum())));
}

void TestDiffView::unsavedFileResolutionSurvivesScrolling() {
  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);
  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("filler"));
  auto conflict = [&](const QString &first, const QString &second) {
    QString text;
    for (int i = 0; i < 20; ++i)
      text += i == 2    ? first + "\n"
              : i == 17 ? second + "\n"
                        : QString("line %1\n").arg(i);
    return writeFiles(workdir, {{"conflict.txt", text}});
  };
  QMap<QString, QString> filler;
  for (int i = 0; i < 100; ++i)
    filler.insert(QString("filler/file%1.txt").arg(i, 3, 10, QChar('0')),
                  "context\nbefore\ncontext\n");

  QVERIFY(conflict("base", "base"));
  QVERIFY(writeFiles(workdir, filler));
  QCOMPARE(runGit(workdir, {"add", "."}), 0);
  QCOMPARE(runGit(workdir, {"commit", "-q", "-m", "base"}), 0);
  QCOMPARE(runGit(workdir, {"checkout", "-q", "-b", "other"}), 0);
  QVERIFY(conflict("theirs 1", "theirs 2"));
  QCOMPARE(runGit(workdir, {"commit", "-q", "-am", "theirs"}), 0);
  QCOMPARE(runGit(workdir, {"checkout", "-q", "-"}), 0);
  QVERIFY(conflict("ours 1", "ours 2"));
  QCOMPARE(runGit(workdir, {"commit", "-q", "-am", "ours"}), 0);
  QVERIFY(runGit(workdir, {"merge", "-q", "other"}) > 0);

  // Changes below the conflicted file to scroll through.
  for (auto it = filler.begin(); it != filler.end(); ++it)
    it.value() = "context\nafter\ncontext\n";
  QVERIFY(writeFiles(workdir, filler));

  git::Repository conflicted = git::Repository::open(workdir.path());
  MainWindow window(conflicted);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));
  RepoView *repoView = window.currentView();
  QTRY_VERIFY_WITH_TIMEOUT(
      repoView->diff().isValid() && repoView->diff().isConflicted(), 10000);
  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto tree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(tree);
  QTRY_VERIFY_WITH_TIMEOUT(tree->model()->rowCount() >= 2, 10000);
  QItemSelection selection;
  for (int row = 0; row < tree->model()->rowCount(); ++row)
    selection.select(tree->model()->index(row, 0),
                     tree->model()->index(row, 0));
  tree->selectionModel()->select(selection,
                                 QItemSelectionModel::ClearAndSelect);
  auto diffView = doubleTree->findChild<DiffView *>();
  QVERIFY(diffView);

  // Choose their side for the whole file without saving it. Widgets of
  // replaced files may still exist until they are deleted, so only look at
  // visible buttons.
  auto button = [&](const char *name) -> QToolButton * {
    for (auto b : diffView->widget()->findChildren<QToolButton *>(name)) {
      if (b->isVisible())
        return b;
    }
    return nullptr;
  };
  QToolButton *theirs = nullptr;
  QTRY_VERIFY((theirs = button("ConflictFileTheirs")) != nullptr);
  theirs->click();
  QVERIFY(!theirs->isEnabled());

  // Scroll far away until files are released, and back.
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  QTRY_VERIFY(scrollBar->maximum() > 4 * diffView->viewport()->height());
  scrollBar->setValue(scrollBar->maximum());
  QTRY_VERIFY(diffView->widget()->findChildren<FileWidget *>().size() < 50);
  qWait(500);
  scrollBar->setValue(0);
  qWait(500);

  theirs = button("ConflictFileTheirs");
  QVERIFY(theirs);
  QVERIFY2(!theirs->isEnabled(), "The unsaved choice was lost");
  QVERIFY(button("ConflictFileSave"));
}

void TestDiffView::loadsUntilScrollbarVisible_data() {
  QTest::addColumn<bool>("manyFiles");
  QTest::addColumn<bool>("committed");

  // Hunks of a single file are only loaded lazily for commit diffs; a working
  // tree diff always loads them all at once.
  QTest::newRow("many files, working tree") << true << false;
  QTest::newRow("many files, commit") << true << true;
  QTest::newRow("many hunks in one file, commit") << false << true;
}

void TestDiffView::loadsUntilScrollbarVisible() {
  QFETCH(bool, manyFiles);
  QFETCH(bool, committed);

  Settings::instance()->setValue(Setting::Id::ShowChangedFilesAsList, false);

  ScratchRepository repo;
  QDir workdir = repo->workdir();
  QVERIFY(workdir.mkpath("files"));

  auto before = contents(manyFiles, "before");
  QVERIFY(writeFiles(workdir, before));
  repo->index().setStaged(before.keys(), true);
  QVERIFY(repo->commit("initial"));

  QVERIFY(writeFiles(workdir, contents(manyFiles, "after")));
  if (committed) {
    repo->index().setStaged(before.keys(), true);
    QVERIFY(repo->commit("change"));
  }

  MainWindow window(repo);
  window.show();
  QVERIFY(qWaitForWindowExposed(&window));

  // Tall enough that the first four hunks fit without a scrollbar.
  window.resize(1200, 2000);

  RepoView *repoView = window.currentView();
  if (committed)
    repoView->selectFirstCommit();

  auto doubleTree = repoView->findChild<DoubleTreeWidget *>();
  QVERIFY(doubleTree);
  auto unstagedTree = doubleTree->findChild<TreeView *>("Unstaged");
  QVERIFY(unstagedTree);

  QAbstractItemModel *model = unstagedTree->model();
  QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 1, 10000);

  // Select the folder so the diff view shows every file below it.
  QModelIndex folder = model->index(0, 0);
  QVERIFY(folder.isValid());
  unstagedTree->selectionModel()->select(folder, QItemSelectionModel::Select);

  auto diffView = repoView->findChild<DiffView *>();
  QVERIFY(diffView);
  QScrollBar *scrollBar = diffView->verticalScrollBar();
  auto hunks = [diffView] {
    return diffView->widget()->findChildren<HunkWidget *>();
  };

  // Without the follow-up fetch this stays at zero, since nothing scrolls or
  // resizes once the initial batch fits on screen.
  QTRY_VERIFY_WITH_TIMEOUT(scrollBar->maximum() > 0, 10000);

  int previousCount = -1;
  auto loadingSettled = [&] {
    int count = hunks().size();
    bool settled = count == previousCount;
    previousCount = count;
    return settled;
  };
  QTRY_VERIFY_WITH_TIMEOUT(loadingSettled(), 5000);

  // Once loading stops the scrollbar must still be there, with more than the
  // initial batch of four loaded behind it.
  const QList<HunkWidget *> loaded = hunks();
  QVERIFY(scrollBar->maximum() > 0);
  QVERIFY(loaded.size() > 4);

  // The initial batch of four must fit in the viewport, or this proves nothing.
  QWidget *fourth = loaded.at(3);
  QPoint bottomLeft(0, fourth->height());
  int bottom = fourth->mapTo(diffView->widget(), bottomLeft).y();
  QVERIFY2(bottom < diffView->viewport()->height(),
           "The first four hunks don't fit without a scrollbar");

  // It should stop once the scrollbar shows rather than load everything.
  QVERIFY(loaded.size() < kHunkCount);
}

TEST_MAIN(TestDiffView)

#include "DiffView.moc"
