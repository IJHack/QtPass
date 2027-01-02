// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QThread>
#include <QUuid>
#include <QtTest>
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#ifndef Q_OS_WIN
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <functional>
#endif

#include "../../../src/clipboardmanager.h"
#include "../../../src/enums.h"
#include "../../../src/executor.h"
#include "../../../src/filecontent.h"
#include "../../../src/imitatepass.h"
#include "../../../src/nativegrep.h"
#include "../../../src/pass.h"
#include "../../../src/passwordconfiguration.h"
#include "../../../src/pathvalidator.h"
#include "../../../src/qprogressindicator.h"
#include "../../../src/qtpasslogging.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/simpletransaction.h"
#include "../../../src/sshauthsock.h"
#include "../../../src/templateio.h"
#include "../../../src/userinfo.h"
#include "../../../src/util.h"
#include "../testsettings.h"

using GrepResults = QList<QPair<QString, QStringList>>;
Q_DECLARE_METATYPE(GrepResults)

#if defined(Q_OS_LINUX) && defined(__GLIBC__) &&                               \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 28))
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/syscall.h>
#define QTPASS_FAKE_FILESYSTEM
/**
 * @brief Test doubles for linkat(2) and renameat2(2).
 *
 * libqtpass.a is linked statically into this binary, so these definitions
 * bind before glibc's (as in tst_trayicon). They pass through to the kernel
 * unless a test pretends the filesystem is FAT-like: no hard links (EPERM,
 * what vfat answers) and, one step further, no exclusive rename (EINVAL, what
 * a FUSE filesystem without rename2 answers). Only QtPass's own flag-less
 * linkat() is refused: QTemporaryFile names its O_TMPFILE file through
 * linkat() with AT_EMPTY_PATH or AT_SYMLINK_FOLLOW, which a real FAT mount
 * never reaches because it has no O_TMPFILE either.
 */
static bool fakeNoHardLinks = false;
static bool fakeNoExclusiveRename = false;
extern "C" int linkat(int olddirfd, const char *oldpath, int newdirfd,
                      const char *newpath, int flags) noexcept {
  if (fakeNoHardLinks && flags == 0) {
    errno = EPERM;
    return -1;
  }
  return static_cast<int>(
      syscall(SYS_linkat, olddirfd, oldpath, newdirfd, newpath, flags));
}
extern "C" int renameat2(int olddirfd, const char *oldpath, int newdirfd,
                         const char *newpath, unsigned int flags) noexcept {
  if (fakeNoExclusiveRename) {
    errno = EINVAL;
    return -1;
  }
  return static_cast<int>(
      syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath, flags));
}
#endif

static constexpr int TEST_SIGNAL_TIMEOUT_MS = 3000;
static constexpr int DISTRIBUTION_MIN_PERCENT = 80;
static constexpr int DISTRIBUTION_MAX_PERCENT = 120;
static constexpr int PERCENT_BASE = 100;
static constexpr int RANDOMNESS_TEST_SAMPLE_COUNT = 200;
static constexpr int RANDOMNESS_TEST_PASSWORD_LENGTH = 32;
// Chi-square cutoff for df=9. 30.0 (p = 4.4e-4) produced a spurious failure
// roughly once per 2300 runs, and CI runs this test on five platforms per
// push. 50.0 is p = 1.1e-7; a genuinely broken generator (one of ten
// buckets missing or doubled over 1000 draws) scores above 100, so the test
// keeps catching what it is meant to catch.
static constexpr double CHI_SQUARE_PERMISSIVE_THRESHOLD_DF9 = 50.0;

/**
 * @brief The tst_util class is our first unit test
 */
class tst_util : public QObject {
  Q_OBJECT

public:
  tst_util();
  ~tst_util() override;

public Q_SLOTS:
  void init();
  void cleanup();

private:
  struct PassStoreGuard {
    QString original;
    explicit PassStoreGuard(const QString &orig) : original(orig) {}
    ~PassStoreGuard() { QtPassSettings::setPassStore(original); }
  };

  // Thin subclass that exposes protected members needed by env tests.
  // NOTE: environment() calls updateEnv(), which adds PASSWORD_STORE_* entries
  // to the internal env list and forwards it to exec via setEnvironment().
  // setEnvVar inserts into a QProcessEnvironment, so repeated calls to
  // environment() are idempotent for PASSWORD_STORE_* vars.
  // Tests that call callSetEnvVar() directly work on the same env list, so
  // any subsequent environment() call will re-run updateEnv() and may
  // overwrite those entries — use callSetEnvVar() and environment() in the
  // same test only when the keys don't overlap with PASSWORD_STORE_*.
  class TestPass : public ImitatePass {
  public:
    using Pass::LinkScope;
    using Pass::PathSpelling;
    void callSetEnvVar(const QString &key, const QString &value) {
      setEnvVar(key, value);
    }
    QProcessEnvironment environment() {
      updateEnv();
      return exec.environment();
    }
    void callFinished(int id, int exitCode, const QString &out,
                      const QString &err) {
      finished(id, exitCode, out, err);
    }
    void callPassFinished(int id, int exitCode, const QString &out,
                          const QString &err) {
      Pass::finished(id, exitCode, out, err);
    }
    bool callCreateBackupCommit() { return createBackupCommit(); }
    QProcessEnvironment callStoreEnvironment() { return storeEnvironment(); }
    /// The re-encryption worker's environment, taken when it starts.
    void setReencryptEnv(const QProcessEnvironment &e) { m_reencryptEnv = e; }
    /// execBlocking(), called on another thread: the worker's branch.
    int callExecBlockingOnWorker(const QString &app, const QStringList &args) {
      return execBlocking(app, args);
    }
    void callGitCommit(const QString &file, const QString &msg) {
      gitCommit(file, msg);
    }
    void setInsertPlaced(bool placed) { m_insertPlaced = placed; }
    void callExecuteWrapper(PROCESS id, const QString &app,
                            const QStringList &args) {
      executeWrapper(id, app, args);
    }
    bool
    callRefuseLinkedPath(const QString &path,
                         LinkScope scope = LinkScope::EntryAndParents,
                         PathSpelling spelling = PathSpelling::Configured) {
      return refuseLinkedPath(path, scope, spelling);
    }
    QString callGenerateRandomPassword(const QString &charset,
                                       unsigned int length) {
      return generateRandomPassword(charset, length);
    }
  };

  template <typename T, void (*Setter)(const T &)> struct SettingGuard {
    T original;
    SettingGuard(T orig, const T &newVal) : original(std::move(orig)) {
      Setter(newVal);
    }
    ~SettingGuard() { Setter(original); }
    SettingGuard(const SettingGuard &) = delete;
    SettingGuard &operator=(const SettingGuard &) = delete;
  };

  template <typename T, T AppSettings::*Field> struct AppSettingsGuard {
    T original;
    explicit AppSettingsGuard(const T &newVal)
        : original(QtPassSettings::load().*Field) {
      AppSettings s = QtPassSettings::load();
      s.*Field = newVal;
      QtPassSettings::save(s);
    }
    ~AppSettingsGuard() {
      AppSettings s = QtPassSettings::load();
      s.*Field = original;
      QtPassSettings::save(s);
    }
    AppSettingsGuard(const AppSettingsGuard &) = delete;
    AppSettingsGuard &operator=(const AppSettingsGuard &) = delete;
  };

private Q_SLOTS:
  void initTestCase();
  void cleanupTestCase();
  // Must stay the first test: Util snapshots the environment once per process.
  void findPasswordStoreHonoursPasswordStoreDir();
  void normalizeFolderPath();
  void joinPathTakesAColonNameForAName();
  void readsAColonNamedFileInTheStore();
  void requireExplicitBareRepository_data();
  void requireExplicitBareRepository();
  void requireExplicitBareRepositoryFollowsGitConfigParameters();
  void normalizeFolderPathEdgeCases();
  void fileContent();
  void fileContentEdgeCases();
  void namedValuesTakeValue();
  void namedValuesEdgeCases();
  void totpHiddenFromDisplay();
  void testAwsUrl();
  void regexPatterns();
  void regexPatternEdgeCases();
  void endsWithGpgEdgeCases();
  void userInfoValidity();
  void userInfoValidityEdgeCases();
  void passwordConfigurationCharacters();
  void simpleTransactionBasic();
  void simpleTransactionNested();
  void createGpgIdFile();
  void createGpgIdFileEmptyKeys();
  void generateRandomPassword();
  void boundedRandom();
  void findBinaryInPath();
  void findPasswordStore();
  void configIsValid();
  void findBinaryInPathNotFound();
  void expandTildeHome();
  void expandTildeLeavesOtherPathsAlone();
  void findPasswordStoreAlwaysEndsWithSlash();
  void normalizeFolderPathMultipleCalls();
  void userInfoFullyValid();
  void userInfoMarginallyValid();
  void userInfoIsValid();
  void userInfoCreatedAndExpiry();
  void qProgressIndicatorBasic();
  void qProgressIndicatorStartStop();
  void namedValueBasic();
  void namedValueMultiple();
  void buildClipboardMimeDataUnix();
  void buildClipboardMimeDataWindows();
  void buildClipboardMimeDataMac();
  void utilRegexEnsuresGpg();
  void utilRegexProtocol();
  void isLaunchableWebUrlAccepts();
  void isLaunchableWebUrlRejects();
  void isLaunchableWebUrlBoundsTheHostItNormalises();
  void linkifyUrlsLinksLaunchableWebUrls();
  void linkifyUrlsLeavesNonWebUrlsAsText();
  void linkifyUrlsLinksOnlyWhatReadsAsItOpens();
  void displayableShowsWhatTurnsTheTextAround();
  void boundSpaceRunsCutsOnlyLongRuns();
  void hasLongUnbrokenRunCountsRunsBetweenSpaces();
  void shownNameIsOneBoundedLine();
  void utilRegexNewLines();
  void buildClipboardMimeDataDword();
  void imitatePassResolveMoveDestination();
  void imitatePassResolveMoveDestinationForce();
  void imitatePassResolveMoveDestinationDestExistsNoForce();
  void imitatePassResolveMoveDestinationDir();
  void imitatePassResolveMoveDestinationOwnName();
  void imitatePassResolveMoveDestinationNonExistent();
  void imitatePassResolveMoveDestinationUppercaseGpgNeighbour();
  void getRecipientListBasic();
  void getRecipientListEmpty();
  void getRecipientListWithComments();
  void getRecipientListInvalidKeyId();
  void getRecipientListKeepsEveryGpgSelector();
  void isValidKeyIdBasic();
  void isValidKeyIdWith0xPrefix();
  void isValidKeyIdWithEmail();
  void isValidKeyIdUserIdSelectors();
  void isValidKeyIdInvalid();
  void getGpgIdPathBasic();
  void getGpgIdPathSubfolder();
  void getGpgIdPathNotFound();
  void getGpgIdPathSiblingStoreIsOutside();
  void getGpgIdPathOfAFolderIsTheFoldersOwn();
  void findBinaryInPathReturnedPathIsAbsolute();
  void findBinaryInPathReturnedPathIsExecutable();
  void findBinaryInPathMultipleKnownBinaries();
  void findBinaryInPathConsistency();
  void findBinaryInPathResultContainsBinaryName();
  void findBinaryInPathTempExecutableInTempDir();
  void findBinaryInPathWithConstQString();
  void findBinaryInPathEmptyString();
  void findBinaryInPathStringLiteral();
  void findBinaryInPathSkipsDirectoryNamedLikeBinary();
  void findBinaryInPathSkipsNonExecutableFile();
  void findBinaryInPathEmptyEntriesDoNotResolveToCwd();
  void findBinaryInPathEmptySearchPathsFindsNothing();
  void findBinaryInPathSearchPathsRejectAbsoluteAndRelativePaths();
  void setEnvVarAdds();
  void setEnvVarUpdates();
  void setEnvVarRemoves();
  void setEnvVarNoopOnMissingRemove();
  void gpgHomeExportedWhenItExists();
  void gpgHomeMissingFallsBackAndWarns();
  void gpgHomeClearedRestoresInheritedValue();
  void updateEnvSetsExpectedVars();
  void updateEnvKeepsAnExportedSigningKey();
  void updateEnvEmptyCustomCharsetFallsBackToAllChars();
  void updateEnvWslenvContainsRequiredVars();
  void gpgOptsCarryTheOutputLimitAfterTheUsersOwn();
  void passUmaskReadsOctalOrFallsBackTo077();
  void processDefaultsClearGitRedirectsAndSetTheUmask();
  void mkpathForStoreFollowsTheStoreUmask();
  void gitDoesNotClimbAboveTheStore();
  void gitStaysInTheStoreWhenItsParentHoldsTheSeparator();
  void repositoryPassClimbsToMatchesGit();
  void repositoryPassClimbsToNeverBlocksOnHead();
  void gitPinIsJudgedWhenGitRuns();
  void gitPinHonoursSafeDirectory();
  void readRegularFileIsBoundedAndRegular();
  void gitTakesStorePathsLiterally();
  void gpgErrorMessageKeyExpiredStatusToken();
  void gpgErrorMessageKeyRevokedStatusToken();
  void gpgErrorMessageNoPubkeyStatusToken();
  void gpgErrorMessageInvRecpStatusToken();
  void gpgErrorMessageFailureStatusToken();
  void gpgErrorMessageKeyExpiredFallback();
  void gpgErrorMessageRevokedFallback();
  void gpgErrorMessageNoPubkeyFallback();
  void gpgErrorMessageUnusableKeyFallback();
  void gpgErrorMessageEncryptionFailedFallback();
  void gpgErrorMessageUnknownReturnsEmpty();
  void gpgErrorMessageStatusTokenTakesPriorityOverFallback();
  // ImitatePass::Grep / helpers
  void grepMatchFileFailedDecryptReturnsEmpty();
  void grepDoesNotFollowALinkPulledInMidSearch();
  void readRegularFileUnderFollowsNoLinkBelowTheRoot();
  void storeListsAreReadWithoutFollowingAFolderLink();
  void grepScanStoreEmptyDirReturnsEmpty();
  void grepCancelEndsARunningGpg();
  void grepTakesABoundedNumberOfMatches();
  void grepMarksThePasswordAndOtpSecrets();
  void grepImitatePassEmptyStoreEmitsEmpty();
  void grepImitatePassInvalidRegexEmitsEmpty();
  // SSH_AUTH_SOCK auto-probe (issue #543)
  void sshAuthSockOverrideRoundtrip();
  void sshAuthSockOverrideEmptyByDefault();
  void initialiseSshAuthSockHonoursExistingEnv();
  void initialiseSshAuthSockUsesOverride();
  void initialiseSshAuthSockNoOverrideNoEnvProbes();
  void initialiseSshAuthSockOverrideSkipsAgentValidation();
  void initialiseSshAuthSockEmptyOverrideFallsThrough();
  // Path-traversal hardening (security)
  void isPathInStoreHappyPath();
  void isPathInStoreRejectsDotDotEscape();
  void isPathInStoreRejectsAbsoluteOutside();
  void isPathInStoreRejectsSymlinkEscape();
  void isPathInStoreAllowsNewChild();
  void isPathInStoreRejectsEmptyArgs();
  void storeRelativePathFollowsTheCheck();
  void isTargetSpelledNamesOnlyTheTargetSpelling();
  // .gpg-id permission hardening (security)
  void writeGpgIdFileSetsOwnerOnlyPerms();
  void writeGpgIdFileCanBeWrittenAgainAfterLockingDown();
  void writeGpgIdFileKeepsTheOldListWhenTheWriteFails();
  // SSH_AUTH_SOCK override soft-validation (Settings dialog warning)
  void sshAuthSockOverrideStatusDoesNotExist();
  void sshAuthSockOverrideStatusRegularFileRejected();
  void sshAuthSockOverrideStatusNotReadable();
  void sshAuthSockOverrideStatusValid();
  void readTemplatesNoFile();
  void readTemplatesSingleSection();
  void readTemplatesMultipleSections();
  void templateSecretMarkerLines();
  void aSecretMarkWithAColonNamesTheFieldAsAnEntryReadsIt();
  void readSecretFieldsFromEverySection();
  void templateFieldsSkipCommentLines();
  void templateFieldsAreCappedLikeAnEntrys();
  void readTemplatesEmptySectionIgnored();
  void readTemplatesCommentsIgnored();
  void writeTemplatesRoundTrip();
  void writeTemplatesEmptyHash();
  void writeTemplatesSortedKeys();
  void getFolderTemplateInCurrent();
  void getFolderTemplateInParent();
  void getFolderTemplateNoneFound();
  void getFolderTemplateCommentIgnored();
  void templateFilesMustBeRegularAndSmall();
  // normalizeFolderPath — new contract (always forward slash)
  void normalizeFolder();
  // ImitatePass::createBackupCommit must not sweep up untracked files (#1682)
  void createBackupCommitLeavesUntrackedFilesAlone();
  void commitsAreSignedWhenTheStoreAsks();
  void createBackupCommitSkipsWhenOnlyUntrackedFiles();
  // Scan ANT-2026-K22L035R: an earlier pull's leftovers are not the user's
  void createBackupCommitRefusesWhatThePullLeft();
  // ImitatePass::Init must stage a .gpg-id that exists on disk but is not
  // tracked by git yet (follow-up to #1685)
  void initStagesUntrackedGpgId();
  void loggingCategoryIsQuietUntilAsked();
  void regularFilesUnderWalksRealDirectoriesOnly();
  void regularFilesUnderLeavesSymlinksOut();
  void regularFilesUnderLeavesJunctionsOut();
  void regularFilesUnderReportsSpecialFilesUnderAWantedName();
  void regularFilesUnderReportsFoldersItCannotRead();
  void regularFilesUnderReportsFoldersWithUnreadableNames();
  void stagedWriteCatchesAFileSwappedUnderTheTemporary();
  void directoriesUnderListsRealVisibleFoldersOnly();
  void newEntryFoldersStopAtTheirLimits();
  void isLinkedFolderSeesThroughATrailingSeparator();
  void isUnderLinkChecksEveryFolderOnTheWay();
  void replaceFileRenamesOverALinkAndNeverThroughIt();
  void replaceFileWithoutHardLinksStillRefusesATakenName();
  void replaceFileWithoutReplaceUndoesALinkItCannotFinish();
  void newEntryIsWrittenOnAFilesystemWithoutHardLinks();
  void openRegularFileDoesNotFollowLinksOrOpenSpecialFiles();
  void writeFileReplacingStagesAndNeverWritesThroughALink();
  void copyFileReplacingCopiesRegularFilesOnlyAndOwnerOnly();
  void stageFileReplacingRefusesAFileSwappedUnderItsTemporary();
  void removeTreeDoesNotFollowSymlinks();
  void removeTreeDoesNotFollowJunctions();
  // Pass environment set-up
  void wslenvMergesIntoAnInheritedEntry();
  void gpgHomeMissingFallsBackToInheritedGnupghome();
  // Pass::generatePassword
  void generatePasswordPwgenPassesTheConfiguredFlags();
  void generatePasswordPwgenNegatedFlags();
  void generatePasswordPwgenFailureYieldsEmpty();
  void generatePasswordPwgenEmptyOutputIsReported();
  void generatePasswordNoCharactersAtAllIsCritical();
  void generateRandomPasswordEmptyInputsYieldEmpty();
  // gpg / gpgconf discovery
  void getDefaultKeyTemplateFallsBackToRsa();
  void resolveGpgconfCommandWslRunsGpgconfNextToGpg();
  void resolveGpgconfCommandRelativePathFallsBack();
  void resolveGpgconfCommandFindsGpgconfNextToGpg();
  void generateGpgKeysKillsAgentAndFeedsTheBatch();
  void generateGpgKeysWarnsWhenGpgconfFails();
  void listKeysReturnsNothingWhenGpgFails();
  // Pass::finished error routing
  void gpgErrorMessageGenericEncryptionFailed();
  void passFinishedInsertErrorIsFriendlyWithHumanLines();
  void passFinishedInsertErrorOnlyStatusLinesIsFriendlyOnly();
  void passFinishedInsertErrorEmitsInsertFailed();
  void passFinishedGenkeysErrorEmitsFailed();
  void executeWrapperWithoutInputRunsTheCommand();
  void refuseLinkedPathRefusesAndReleasesTheUi();
  void refuseLinkedPathWarnsOnlyOnAnUnplacedTargetSpelling();
  void recipientsForEditingSignedStoreWithoutListIsVerified();
  void recipientsForEditingRefusesAFolderWhoseListIsALink();
  void recipientsForEditingSaysWhenAnUnsignedListCannotBeRead();
  // Util paths and files
  void findBinaryInPathRelativePathIsNotTheCwd();
  void configIsValidWslLauncherThatCannotRunIsInvalid();
  void writeFileReplacingCannotReplaceADirectory();
  void removeTreeReportsWhatItCannotRemove();

private:
  // Write an executable POSIX shell script; returns its path.
  static QString writeScript(const QString &path, const QByteArray &body);
  // Run git in `dir`; returns false on launch failure or non-zero exit. Stdout
  // is stored in `out` when given.
  static bool runGit(const QString &gitExe, const QString &dir,
                     const QStringList &args, QString *out = nullptr);
  // git init + identity + signing off, plus one committed tracked file. Empty
  // string when git is not installed; the caller QSKIPs.
  static QString setUpBackupRepo(const QString &dir, QString *gitExe);
};

/**
 * @brief tst_util::tst_util basic constructor
 */
tst_util::tst_util() = default;

/**
 * @brief tst_util::~tst_util basic destructor
 */
tst_util::~tst_util() = default;

/**
 * @brief tst_util::init unit test init method
 */
void tst_util::init() {
  // Intentionally left empty: no per-test setup required.
}

/**
 * @brief tst_util::cleanup unit test cleanup method
 */
void tst_util::cleanup() {
  // Intentionally left empty: no per-test cleanup required.
}

/**
 * @brief tst_util::cleanupTestCase test case cleanup method
 */
void tst_util::initTestCase() {
  isolateTestSettings();
  // None of the user's own git config: a safe.directory there would trust
  // the stores the tests hand to another user.
  qputenv("GIT_CONFIG_NOSYSTEM", "1");
  qputenv("GIT_CONFIG_GLOBAL", "/dev/null");
  qunsetenv("GIT_CONFIG_COUNT");
  qunsetenv("GIT_CONFIG_PARAMETERS");
}

void tst_util::cleanupTestCase() {
  // No test case cleanup required; function intentionally left empty.
}

/**
 * @brief tst_util::normalizeFolderPath test to check correct working
 * of Util::normalizeFolderPath the paths should always end with '/'
 */
void tst_util::normalizeFolderPath() {
  QString result;

  // Path without trailing slash — slash must be appended.
  result = Util::normalizeFolderPath("test");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("test/"));

  // Path already ending with '/' — must be idempotent (no double slash).
  result = Util::normalizeFolderPath("test/");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("test/"));

  // Nested path without trailing slash.
  result = Util::normalizeFolderPath("test/subdir");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("test/subdir/"));

  // Mixed separators: the function does NOT normalize backslashes; callers
  // should run QDir::cleanPath() first if needed.
  result = Util::normalizeFolderPath("test/subdir\\folder");
  QVERIFY(result.endsWith('/'));
  QVERIFY(result.contains("test"));
  QVERIFY(result.contains("subdir"));
  QVERIFY(result.contains("folder"));
}

void tst_util::fileContent() {
  NamedValue key = {"key", "val"};
  NamedValue key2 = {"key2", "val2"};
  QString password = "password";

  FileContent fc = FileContent::parse("password\n", {}, false);
  QCOMPARE(fc.getPassword(), password);
  QCOMPARE(fc.getNamedValues(), {});
  QCOMPARE(fc.getRemainingData(), QString());

  fc = FileContent::parse("password", {}, false);
  QCOMPARE(fc.getPassword(), password);
  QCOMPARE(fc.getNamedValues(), {});
  QCOMPARE(fc.getRemainingData(), QString());

  fc = FileContent::parse("password\nfoobar\n", {}, false);
  QCOMPARE(fc.getPassword(), password);
  QCOMPARE(fc.getNamedValues(), {});
  QCOMPARE(fc.getRemainingData(), QString("foobar\n"));

  fc = FileContent::parse("password\nkey: val\nkey2: val2", {"key2"}, false);
  QCOMPARE(fc.getPassword(), password);
  QCOMPARE(fc.getNamedValues(), NamedValues({key2}));
  QCOMPARE(fc.getRemainingData(), QString("key: val"));

  fc = FileContent::parse("password\nkey: val\nkey2: val2", {"key2"}, true);
  QCOMPARE(fc.getPassword(), password);
  QCOMPARE(fc.getNamedValues(), NamedValues({key, key2}));
  QCOMPARE(fc.getRemainingData(), QString());
}

void tst_util::namedValuesTakeValue() {
  NamedValues nv = {{"key1", "value1"}, {"key2", "value2"}, {"key3", "value3"}};

  QString val = nv.takeValue("key2");
  QCOMPARE(val, QString("value2"));
  QCOMPARE(nv.length(), 2);
  QVERIFY(!nv.contains({"key2", "value2"}));

  val = nv.takeValue("nonexistent");
  QVERIFY(val.isEmpty());

  val = nv.takeValue("key1");
  QCOMPARE(val, QString("value1"));
  val = nv.takeValue("key3");
  QCOMPARE(val, QString("value3"));
  QVERIFY(nv.isEmpty());
}

void tst_util::totpHiddenFromDisplay() {
  FileContent fc = FileContent::parse(
      "password\notpauth://totp/Test?secret=JBSWY3DPEHPK3PXP\nkey: value\n", {},
      false);

  QString remaining = fc.getRemainingData();
  QVERIFY(remaining.contains("otpauth://"));
  QVERIFY(remaining.contains("key: value"));

  QString display = fc.getRemainingDataForDisplay();
  QVERIFY(!display.contains("otpauth"));
  QVERIFY(display.contains("key: value"));

  fc = FileContent::parse(
      "password\nOTPAUTH://TOTP/Test?secret=JBSWY3DPEHPK3PXP\n", {}, false);
  QVERIFY(fc.getRemainingDataForDisplay().isEmpty());
}

void tst_util::testAwsUrl() {
  QRegularExpression proto = Util::protocolRegex();

  QRegularExpressionMatch match1 =
      proto.match("https://rh-dev.signin.aws.amazon.com/console");
  QVERIFY2(match1.hasMatch(), "Should match AWS console URL");
  QString captured1 = match1.captured(1);
  QVERIFY2(captured1.contains("amazon.com"), "Should include full URL");

  QRegularExpressionMatch match2 = proto.match("https://test-example.com/path");
  QVERIFY2(match2.hasMatch(), "Should match URL with dash");
  QString captured2 = match2.captured(1);
  QVERIFY2(captured2.contains("test-example.com"),
           "Should include full domain");
}

void tst_util::regexPatterns() {
  QRegularExpression gpg = Util::endsWithGpg();
  QVERIFY(gpg.match("test.gpg").hasMatch());
  QVERIFY(gpg.match("folder/test.gpg").hasMatch());
  QVERIFY(!gpg.match("test.gpg~").hasMatch());
  QVERIFY(!gpg.match("test.gpg.bak").hasMatch());

  QRegularExpression proto = Util::protocolRegex();
  QVERIFY(proto.match("https://example.com").hasMatch());
  QVERIFY(proto.match("ssh://user@host/path").hasMatch());
  QVERIFY(proto.match("ftp://server/file").hasMatch());
  QVERIFY(proto.match("webdav://localhost/share").hasMatch());
  QVERIFY(!proto.match("not a url").hasMatch());
  QRegularExpressionMatch urlWithTrailingTextMatch =
      proto.match("https://example.com/ is the address");
  QVERIFY(urlWithTrailingTextMatch.hasMatch());
  QString captured = urlWithTrailingTextMatch.captured(1);
  QVERIFY2(!captured.contains(" "), "URL should not include space");
  QVERIFY2(!captured.contains("<"), "URL should not include <");
  QVERIFY2(captured == "https://example.com/", "URL should stop at space");

  QRegularExpressionMatch urlWithFragmentMatch =
      proto.match("Link: https://test.org/path?q=1#frag");
  QVERIFY(urlWithFragmentMatch.hasMatch());
  captured = urlWithFragmentMatch.captured(1);
  QVERIFY2(captured.contains("?"), "URL should include query params");
  QVERIFY2(captured.contains("#"), "URL should include fragment");
  QVERIFY2(!captured.contains(" now"), "URL should not include trailing text");

  QRegularExpression nl = Util::newLinesRegex();
  QVERIFY(nl.match("\n").hasMatch());
  QVERIFY(nl.match("\r").hasMatch());
  QVERIFY(nl.match("\r\n").hasMatch());
}

void tst_util::normalizeFolderPathEdgeCases() {
  // Empty string -> "/" (a single forward slash is appended).
  QString result = Util::normalizeFolderPath("");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("/"));

  // Already a single '/' -> idempotent.
  result = Util::normalizeFolderPath("/");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("/"));

  // Already-normalized deep path -> idempotent.
  result = Util::normalizeFolderPath("path/to/dir/");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("path/to/dir/"));

  // Path without trailing slash -> slash added.
  result = Util::normalizeFolderPath("path/to/dir");
  QVERIFY(result.endsWith('/'));
  QCOMPARE(result, QStringLiteral("path/to/dir/"));

  // Path ending with a Windows backslash: the function appends '/' after the
  // backslash because it only checks for '/'.  Callers that need normalized
  // separators should run QDir::cleanPath() before calling this function.
  result = Util::normalizeFolderPath("C:\\Users\\test");
  QVERIFY(result.endsWith('/'));
}

void tst_util::fileContentEdgeCases() {
  FileContent fc = FileContent::parse("", {}, false);
  QVERIFY(fc.getPassword().isEmpty());

  fc = FileContent::parse("pass\nusername: user@example.com\npassword: "
                          "secret\nurl: https://login.com\n",
                          {"username", "password", "url"}, false);
  QVERIFY(fc.getNamedValues().length() >= 3);

  fc = FileContent::parse("pass\nkey: value with spaces\n", {"key"}, true);
  NamedValues nv = fc.getNamedValues();
  QCOMPARE(nv.length(), 1);
  QCOMPARE(nv.at(0).name, QString("key"));
  QVERIFY(nv.at(0).value.contains("spaces"));

  fc = FileContent::parse("pass\n://something\n", {}, false);
  QVERIFY(fc.getRemainingData().contains("://"));

  fc = FileContent::parse("pass\nno colon line\n", {}, false);
  QVERIFY(fc.getRemainingData().contains("no colon line"));

  fc = FileContent::parse("pass\nkey: value\nkey2: duplicate\n", {}, true);
  QVERIFY(fc.getNamedValues().length() >= 2);

  fc = FileContent::parse("pass\n", {}, false);
  QCOMPARE(fc.getPassword(), QString("pass"));
  QVERIFY(fc.getNamedValues().isEmpty());
}

void tst_util::namedValuesEdgeCases() {
  NamedValues nv;
  QVERIFY(nv.isEmpty());
  QVERIFY(nv.takeValue("nonexistent").isEmpty());

  NamedValue n1 = {"key", "value"};
  nv.append(n1);
  QCOMPARE(nv.length(), 1);
  NamedValue n2 = {"key2", "value2"};
  nv.append(n2);
  QCOMPARE(nv.length(), 2);

  nv.clear();
  QVERIFY(nv.isEmpty());
  QVERIFY(nv.takeValue("anything").isEmpty());
}

void tst_util::regexPatternEdgeCases() {
  const QRegularExpression &gpg = Util::endsWithGpg();
  QVERIFY(gpg.match(".gpg").hasMatch());
  QVERIFY(gpg.match("a.gpg").hasMatch());
  QVERIFY(!gpg.match("test.gpgx").hasMatch());

  const QRegularExpression &proto = Util::protocolRegex();
  QVERIFY(proto.match("webdavs://secure.example.com").hasMatch());
  QVERIFY(proto.match("ftps://ftp.server.org").hasMatch());
  QVERIFY(proto.match("sftp://user:pass@host").hasMatch());
  // file:/// URLs are not matched - see Util::protocolRegex()
  QVERIFY(!proto.match("file:///path/to/file").hasMatch());

  const QRegularExpression &nl = Util::newLinesRegex();
  QVERIFY(nl.match("\n").hasMatch());
  QVERIFY(nl.match("\r").hasMatch());
  QVERIFY(nl.match("\r\n").hasMatch());
}

void tst_util::endsWithGpgEdgeCases() {
  const QRegularExpression &gpg = Util::endsWithGpg();
  QVERIFY(!gpg.match(".gpgx").hasMatch());
  QVERIFY(!gpg.match("test.gpg.bak").hasMatch());
  QVERIFY(!gpg.match("test.gpg~").hasMatch());
  QVERIFY(!gpg.match("test.gpg.orig").hasMatch());
  QVERIFY(gpg.match("test.gpg").hasMatch());
  QVERIFY(gpg.match("test/path/file.gpg").hasMatch());
  QVERIFY(gpg.match("/absolute/path/file.gpg").hasMatch());
  QVERIFY(gpg.match("file name with spaces.gpg").hasMatch());
}

void tst_util::userInfoValidity() {
  UserInfo info;
  info.validity = 'f';
  QVERIFY(info.fullyValid());
  QVERIFY(!info.marginallyValid());
  QVERIFY(info.isValid());

  info.validity = 'u';
  QVERIFY(info.fullyValid());
  QVERIFY(!info.marginallyValid());
  QVERIFY(info.isValid());

  info.validity = 'm';
  QVERIFY(!info.fullyValid());
  QVERIFY(info.marginallyValid());
  QVERIFY(info.isValid());

  info.validity = 'n';
  QVERIFY(!info.fullyValid());
  QVERIFY(!info.marginallyValid());
  QVERIFY(!info.isValid());

  info.validity = 'e';
  QVERIFY(!info.isValid());
}

void tst_util::userInfoValidityEdgeCases() {
  UserInfo info;
  info.validity = '-';
  QVERIFY(!info.isValid());

  info.validity = 'q';
  QVERIFY(!info.isValid());

  char nullChar = '\0';
  info.validity = nullChar;
  QVERIFY(!info.isValid());

  QVERIFY(!info.have_secret);
  QVERIFY(!info.enabled);
}

void tst_util::passwordConfigurationCharacters() {
  PasswordConfiguration config;
  QCOMPARE(config.length, 16);
  QCOMPARE(config.selected, PasswordConfiguration::ALLCHARS);

  QVERIFY(!config.Characters[PasswordConfiguration::ALLCHARS].isEmpty());
  QVERIFY(!config.Characters[PasswordConfiguration::ALPHABETICAL].isEmpty());
  QVERIFY(!config.Characters[PasswordConfiguration::ALPHANUMERIC].isEmpty());
  QVERIFY(!config.Characters[PasswordConfiguration::CUSTOM].isEmpty());

  QVERIFY(config.Characters[PasswordConfiguration::ALLCHARS].length() >
          config.Characters[PasswordConfiguration::ALPHABETICAL].length());

  QVERIFY(config.Characters[PasswordConfiguration::ALPHANUMERIC].length() >
          config.Characters[PasswordConfiguration::ALPHABETICAL].length());
}

void tst_util::simpleTransactionBasic() {
  SimpleTransaction transaction;
  transaction.transactionAdd(Enums::PASS_INSERT);
  Enums::PROCESS result = transaction.transactionIsOver(Enums::PASS_INSERT);
  QCOMPARE(result, Enums::PASS_INSERT);
}

void tst_util::simpleTransactionNested() {
  SimpleTransaction transaction;
  transaction.transactionAdd(Enums::PASS_INSERT);
  transaction.transactionAdd(Enums::GIT_PUSH);
  Enums::PROCESS passInsertResult =
      transaction.transactionIsOver(Enums::PASS_INSERT);
  QCOMPARE(passInsertResult, Enums::PASS_INSERT);
  Enums::PROCESS gitPushResult = transaction.transactionIsOver(Enums::GIT_PUSH);
  QCOMPARE(gitPushResult, Enums::GIT_PUSH);
}

void tst_util::createGpgIdFile() {
  QTemporaryDir tempDir;
  QString newDir = tempDir.path() + "/testfolder";
  QVERIFY(QDir().mkdir(newDir));

  QString gpgIdFile = newDir + "/.gpg-id";
  QStringList keyIds = {"ABCDEF12", "34567890"};

  QFile gpgId(gpgIdFile);
  QVERIFY(gpgId.open(QIODevice::WriteOnly));
  for (const QString &keyId : keyIds) {
    gpgId.write((keyId + "\n").toUtf8());
  }
  gpgId.close();

  QVERIFY(QFile::exists(gpgIdFile));

  QFile readFile(gpgIdFile);
  QVERIFY(readFile.open(QIODevice::ReadOnly));
  QString content = QString::fromUtf8(readFile.readAll());
  readFile.close();

  QStringList lines = content.trimmed().split('\n');
  QCOMPARE(lines.size(), 2);
  QCOMPARE(lines[0], QString("ABCDEF12"));
  QCOMPARE(lines[1], QString("34567890"));
}

void tst_util::createGpgIdFileEmptyKeys() {
  QTemporaryDir tempDir;
  QString newDir = tempDir.path() + "/testfolder";
  QVERIFY(QDir().mkdir(newDir));

  QString gpgIdFile = newDir + "/.gpg-id";

  QFile gpgId(gpgIdFile);
  QVERIFY(gpgId.open(QIODevice::WriteOnly));
  gpgId.close();

  QVERIFY(QFile::exists(gpgIdFile));

  QFile readFile(gpgIdFile);
  QVERIFY(readFile.open(QIODevice::ReadOnly));
  QString content = QString::fromUtf8(readFile.readAll());
  readFile.close();

  QVERIFY(content.isEmpty());
}

void tst_util::generateRandomPassword() {
  AppSettingsGuard<bool, &AppSettings::usePwgen> disablePwgenGuard{false};

  ImitatePass pass;
  QString charset = "abcdefghijklmnopqrstuvwxyz";
  QString result = pass.generatePassword(10, charset);

  QCOMPARE(result.length(), 10);
  for (const QChar &ch : result) {
    QVERIFY2(
        charset.contains(ch),
        "Generated password contains character outside the specified charset");
  }

  result = pass.generatePassword(100, "abcd");
  QCOMPARE(result.length(), 100);
  for (const QChar &ch : result) {
    QVERIFY2(
        QStringLiteral("abcd").contains(ch),
        "Generated password contains character outside the specified charset");
  }

  result = pass.generatePassword(0, "");
  QVERIFY(result.isEmpty());

  result = pass.generatePassword(50, "ABC");
  QCOMPARE(result.length(), 50);
  for (const QChar &ch : result) {
    QVERIFY2(
        QStringLiteral("ABC").contains(ch),
        "Generated password contains character outside the specified charset");
  }

  const QString randomCharset = QStringLiteral("abcd");
  const QString first = pass.generatePassword(32, randomCharset);
  bool foundDifferent = false;

  // Distribution sanity check for small charset: all characters should appear
  // and none should be excessively under/over-represented.
  QMap<QChar, int> frequencies;
  for (const QChar &ch : randomCharset) {
    frequencies.insert(ch, 0);
  }

  // Keep total draws high enough for a stable sanity check while staying fast:
  // RANDOMNESS_TEST_SAMPLE_COUNT * RANDOMNESS_TEST_PASSWORD_LENGTH = 6400
  // generated characters. For a 4-character charset this yields an expected
  // ~1600 occurrences per character, which is sufficient to detect obvious
  // under/over-representation in this unit test.
  const int samplePasswords = RANDOMNESS_TEST_SAMPLE_COUNT;
  const int sampleLength = RANDOMNESS_TEST_PASSWORD_LENGTH;
  for (int i = 0; i < samplePasswords; ++i) {
    const QString candidate =
        pass.generatePassword(sampleLength, randomCharset);
    QVERIFY2(candidate.length() == sampleLength,
             "Generated password should have expected length");
    if (!foundDifferent && candidate != first) {
      foundDifferent = true;
    }
    for (const QChar &ch : candidate) {
      QVERIFY2(randomCharset.contains(ch),
               "Generated password contains character outside the specified "
               "charset");
      ++frequencies[ch];
    }
  }

  const int totalChars = samplePasswords * sampleLength;
  const int expectedPerChar = totalChars / randomCharset.size();
  // Use ±20% bounds for stricter distribution check
  const int minAllowed =
      expectedPerChar * DISTRIBUTION_MIN_PERCENT / PERCENT_BASE;
  const int maxAllowed =
      expectedPerChar * DISTRIBUTION_MAX_PERCENT / PERCENT_BASE;
  for (const QChar &ch : randomCharset) {
    const int count = frequencies.value(ch);
    QVERIFY2(
        count > 0,
        "A charset character never appeared; randomness coverage is broken");
    QVERIFY2(count >= minAllowed && count <= maxAllowed,
             "Character distribution is unexpectedly skewed");
  }

  QVERIFY2(
      foundDifferent,
      "Multiple generated passwords were identical; randomness may be broken");
}

void tst_util::boundedRandom() {
  AppSettingsGuard<bool, &AppSettings::usePwgen> disablePwgenGuard{false};

  ImitatePass pass;

  QVector<quint32> counts(10, 0);
  const int iterations = 1000;

  for (int i = 0; i < iterations; ++i) {
    QString result = pass.generatePassword(1, "0123456789");
    quint32 val = result.at(0).digitValue();
    QVERIFY2(val < 10, "generatePassword should only return digit characters");
    counts[val]++;
  }

  for (int i = 0; i < 10; ++i) {
    QVERIFY2(counts[i] > 0, "Each digit should appear at least once");
  }

  const double expected = static_cast<double>(iterations) / 10.0;
  double chi2 = 0.0;
  for (int i = 0; i < 10; ++i) {
    const double count = static_cast<double>(counts[i]);
    chi2 += (count - expected) * (count - expected) / expected;
  }
  // For 10 buckets, df = 9; see CHI_SQUARE_PERMISSIVE_THRESHOLD_DF9 for the
  // false-positive rate this cutoff was chosen for.
  QVERIFY2(
      chi2 < CHI_SQUARE_PERMISSIVE_THRESHOLD_DF9,
      qPrintable(
          QStringLiteral("Chi-square %1 exceeds permissive threshold %2 (df=9)")
              .arg(chi2)
              .arg(CHI_SQUARE_PERMISSIVE_THRESHOLD_DF9)));
}

void tst_util::findBinaryInPath() {
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd.exe");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  QString result = Util::findBinaryInPath(binaryName);
  QVERIFY2(!result.isEmpty(), "Should find a standard shell in PATH");
  QVERIFY(result.contains(binaryName));

  result = Util::findBinaryInPath("nonexistentbinary12345");
  QVERIFY(result.isEmpty());
}

void tst_util::findPasswordStore() {
  QString result = Util::findPasswordStore();
  QVERIFY(!result.isEmpty());
  QVERIFY(result.endsWith('/'));
}

void tst_util::configIsValid() {
  QTemporaryDir tempDir;
  QVERIFY2(tempDir.isValid(), "Temporary directory should be created");

  PassStoreGuard guard(QtPassSettings::getPassStore());

  SettingGuard<bool, QtPassSettings::setUsePass> usePassGuard{
      QtPassSettings::load().usePass, false};

  // No .gpg-id in this store => config must be invalid.
  QtPassSettings::setPassStore(tempDir.path());
  bool isValid = Util::configIsValid(QtPassSettings::load());
  QVERIFY2(!isValid, "Expected invalid config when .gpg-id is missing");

  // Create .gpg-id, then force invalid executable configuration.
  QFile gpgIdFile(tempDir.path() + QDir::separator() +
                  QStringLiteral(".gpg-id"));
  QVERIFY2(gpgIdFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
           "Should be able to create .gpg-id");
  gpgIdFile.write("test@example.com\n");
  gpgIdFile.close();

  const QString savedGpgExe = QtPassSettings::load().gpgExecutable;
  struct RestoreGpg {
    QString saved;
    ~RestoreGpg() {
      AppSettings s = QtPassSettings::load();
      s.gpgExecutable = saved;
      QtPassSettings::save(s);
    }
  } gpgRestore{savedGpgExe};

  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = QString();
    QtPassSettings::save(s);
  }
  isValid = Util::configIsValid(QtPassSettings::load());
  QVERIFY2(!isValid, "Expected invalid config when .gpg-id exists but gpg "
                     "executable is missing");

  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = QStringLiteral("definitely_nonexistent_gpg_binary_12345");
    QtPassSettings::save(s);
  }
  isValid = Util::configIsValid(QtPassSettings::load());
  QVERIFY2(!isValid, "Expected invalid config when .gpg-id exists but gpg "
                     "executable is invalid");
}

void tst_util::findBinaryInPathNotFound() {
  QString result = Util::findBinaryInPath("this-binary-does-not-exist-12345");
  QVERIFY(result.isEmpty());
}

/// "~" and "~/..." are expanded; this is what PASSWORD_STORE_DIR set outside a
/// shell (systemd unit, .desktop entry) hands us.
void tst_util::expandTildeHome() {
  QCOMPARE(Util::expandTilde(QStringLiteral("~")), QDir::homePath());
  QCOMPARE(Util::expandTilde(QStringLiteral("~/store")),
           QDir::homePath() + QStringLiteral("/store"));
  QCOMPARE(Util::expandTilde(QStringLiteral("~/a/b/")),
           QDir::homePath() + QStringLiteral("/a/b/"));
}

/// Everything else is returned untouched, "~user" forms included: resolving
/// another user's home is deliberately not attempted.
void tst_util::expandTildeLeavesOtherPathsAlone() {
  for (const QString &path :
       {QStringLiteral("/absolute/path"), QStringLiteral("relative/path"),
        QStringLiteral("~someoneelse"), QStringLiteral("~someone/else"),
        QStringLiteral("a~b"), QString()}) {
    QCOMPARE(Util::expandTilde(path), path);
  }
}

/// Whatever the environment says, the store path is a normalised folder path.
void tst_util::findPasswordStoreAlwaysEndsWithSlash() {
  const QString result = Util::findPasswordStore();
  QVERIFY(!result.isEmpty());
  QVERIFY2(result.endsWith('/'), qPrintable(result));
  QCOMPARE(result, QDir::cleanPath(result) + QStringLiteral("/"));
}

void tst_util::normalizeFolderPathMultipleCalls() {
  QString result1 = Util::normalizeFolderPath("test1");
  QString result2 = Util::normalizeFolderPath("test2");
  QVERIFY(result1.endsWith('/'));
  QVERIFY(result2.endsWith('/'));
  QCOMPARE(result1, QStringLiteral("test1/"));
  QCOMPARE(result2, QStringLiteral("test2/"));
}

void tst_util::userInfoFullyValid() {
  UserInfo ui;
  ui.validity = 'f';
  QVERIFY(ui.fullyValid());
  ui.validity = 'u';
  QVERIFY(ui.fullyValid());
  ui.validity = '-';
  QVERIFY(!ui.fullyValid());
}

void tst_util::userInfoMarginallyValid() {
  UserInfo ui;
  ui.validity = 'm';
  QVERIFY(ui.marginallyValid());
  ui.validity = 'f';
  QVERIFY(!ui.marginallyValid());
}

void tst_util::userInfoIsValid() {
  UserInfo ui;
  ui.validity = 'f';
  QVERIFY(ui.isValid());
  ui.validity = 'm';
  QVERIFY(ui.isValid());
  ui.validity = '-';
  QVERIFY(!ui.isValid());
}

void tst_util::userInfoCreatedAndExpiry() {
  UserInfo ui;
  ui.name = "Test User";
  ui.key_id = "ABCDEF12";

  // Verify fields were set correctly
  QVERIFY2(ui.name == QString("Test User"),
           "UserInfo name field should be set.");
  QVERIFY2(ui.key_id == QString("ABCDEF12"),
           "UserInfo key_id field should be set.");

  QVERIFY(!ui.created.isValid());
  QVERIFY(!ui.expiry.isValid());

  QDateTime future = QDateTime::currentDateTime().addYears(1);
  ui.expiry = future;
  QVERIFY(ui.expiry.isValid());
  QVERIFY(ui.expiry.toSecsSinceEpoch() > 0);

  QDateTime past = QDateTime::currentDateTime().addYears(-1);
  ui.created = past;
  QVERIFY(ui.created.isValid());
  QVERIFY(ui.created.toSecsSinceEpoch() > 0);
}

void tst_util::qProgressIndicatorBasic() {
  QProgressIndicator pi;
  QVERIFY(!pi.isAnimated());
}

void tst_util::qProgressIndicatorStartStop() {
  QProgressIndicator pi;
  pi.startAnimation();
  QVERIFY(pi.isAnimated());
  pi.stopAnimation();
  QVERIFY(!pi.isAnimated());
}

void tst_util::namedValueBasic() {
  NamedValue nv;
  nv.name = "key";
  nv.value = "value";
  QCOMPARE(nv.name, QString("key"));
  QCOMPARE(nv.value, QString("value"));
}

void tst_util::namedValueMultiple() {
  NamedValues nvs;
  NamedValue nv1;
  nv1.name = "user1";
  nv1.value = "pass1";
  nvs.append(nv1);
  QCOMPARE(nvs.size(), 1);
}

void tst_util::imitatePassResolveMoveDestination() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QString srcPath = tmpDir.path() + "/test.gpg";
  QFile srcFile(srcPath);
  QVERIFY(srcFile.open(QFile::WriteOnly));
  srcFile.write("test");
  srcFile.close();

  QString destPath = tmpDir.path() + "/dest.gpg";
  QString result = pass.resolveMoveDestination(srcPath, destPath, false);
  QString expected = destPath;
  QVERIFY2(result == expected, "Destination should have .gpg extension");
}

void tst_util::imitatePassResolveMoveDestinationForce() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QString srcPath = tmpDir.path() + "/test.gpg";
  QFile srcFile(srcPath);
  QVERIFY(srcFile.open(QFile::WriteOnly));
  srcFile.write("test");
  srcFile.close();

  QString destPath = tmpDir.path() + "/existing.gpg";
  QFile destFile(destPath);
  QVERIFY(destFile.open(QFile::WriteOnly));
  destFile.write("old");
  destFile.close();

  QString result = pass.resolveMoveDestination(srcPath, destPath, true);
  QVERIFY2(result == destPath, "Should return dest path when force=true");
}

void tst_util::imitatePassResolveMoveDestinationDestExistsNoForce() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QString srcPath = tmpDir.path() + "/test.gpg";
  QFile srcFile(srcPath);
  QVERIFY(srcFile.open(QFile::WriteOnly));
  srcFile.write("test");
  srcFile.close();

  QString destPath = tmpDir.path() + "/existing.gpg";
  QFile destFile(destPath);
  QVERIFY(destFile.open(QFile::WriteOnly));
  destFile.write("old");
  destFile.close();

  QString result = pass.resolveMoveDestination(srcPath, destPath, false);
  QVERIFY2(result.isEmpty(),
           "Should return empty when dest exists and force=false");
}

// The destination is the path the item is to have, never a folder to put it
// in. An entry sent to the name of an existing folder becomes <folder>.gpg
// beside that folder; a folder sent there is refused, since the name is
// taken. "Into the folder" is for the caller to spell: <folder>/<name>.gpg.
void tst_util::imitatePassResolveMoveDestinationDir() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  const QString srcPath = tmpDir.path() + "/test.gpg";
  {
    QFile srcFile(srcPath);
    QVERIFY(srcFile.open(QFile::WriteOnly));
    srcFile.write("test");
  }
  const QString folder = tmpDir.path() + "/folder";
  const QString other = tmpDir.path() + "/other";
  QVERIFY(QDir().mkdir(folder));
  QVERIFY(QDir().mkdir(other));

  // An entry: the folder's name with .gpg, beside the folder. The folder is
  // not entered, and nothing is refused.
  QString why;
  QCOMPARE(pass.resolveMoveDestination(srcPath, folder, false, &why),
           folder + ".gpg");
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // Into the folder, spelled out; .gpg is appended only when it is missing.
  QCOMPARE(
      pass.resolveMoveDestination(srcPath, folder + "/test.gpg", false, &why),
      folder + "/test.gpg");
  QCOMPARE(pass.resolveMoveDestination(srcPath, folder + "/test", false, &why),
           folder + "/test.gpg");
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // Once an entry has the name <folder>.gpg, it is taken: refused with the
  // reason unless forced, and never resolved into the folder instead.
  {
    QFile taken(folder + ".gpg");
    QVERIFY(taken.open(QFile::WriteOnly));
    taken.write("old");
  }
  QVERIFY(pass.resolveMoveDestination(srcPath, folder, false, &why).isEmpty());
  QVERIFY2(why.contains(QDir::toNativeSeparators(folder + ".gpg")) &&
               why.contains(QStringLiteral("already exists")),
           qPrintable(why));
  why.clear();
  QCOMPARE(pass.resolveMoveDestination(srcPath, folder, true, &why),
           folder + ".gpg");
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // A folder keeps the name as given, so the existing folder is in its way:
  // refused, forced or not, and not entered.
  for (const bool force : {false, true}) {
    why.clear();
    QVERIFY(pass.resolveMoveDestination(other, folder, force, &why).isEmpty());
    QVERIFY2(why.contains(QStringLiteral("A folder named")) &&
                 why.contains(QDir::toNativeSeparators(folder)),
             qPrintable(why));
  }
  // Nor does it replace an entry, with a Yes that was about an entry.
  why.clear();
  QVERIFY(pass.resolveMoveDestination(other, srcPath, true, &why).isEmpty());
  QVERIFY2(why.contains(QStringLiteral("already exists")) &&
               !why.contains(QStringLiteral("A folder named")),
           qPrintable(why));
  why.clear();
  QCOMPARE(pass.resolveMoveDestination(other, folder + "/other", false, &why),
           folder + "/other");
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // The folder the path lies in must exist: none is made on the way.
  QVERIFY(pass.resolveMoveDestination(srcPath, folder + "/missing/test.gpg",
                                      false, &why)
              .isEmpty());
  QVERIFY2(why.contains(QDir::toNativeSeparators(folder + "/missing")) &&
               why.contains(QStringLiteral("does not exist")),
           qPrintable(why));
  QVERIFY(!QFileInfo::exists(folder + "/missing"));
}

/**
 * @brief Its own path: nothing to do and nothing to say. The same item
 *        under another spelling of its name, as a rename in case only
 *        finds on a file system that ignores case, is let through; a hard
 *        link under another name is an entry that is in the way, and so is
 *        a link that points nowhere.
 */
void tst_util::imitatePassResolveMoveDestinationOwnName() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  const QString entry = tmpDir.path() + "/login.gpg";
  {
    QFile file(entry);
    QVERIFY(file.open(QFile::WriteOnly));
    file.write("entry");
  }
  const QString folder = tmpDir.path() + "/team";
  QVERIFY(QDir().mkdir(folder));
  for (const bool force : {false, true}) {
    QString why = QStringLiteral("untouched");
    QVERIFY(pass.resolveMoveDestination(entry, entry, force, &why).isEmpty());
    QVERIFY(pass.resolveMoveDestination(entry, tmpDir.path() + "/login", force,
                                        &why)
                .isEmpty());
    QVERIFY(pass.resolveMoveDestination(folder, folder, force, &why).isEmpty());
    QCOMPARE(why, QStringLiteral("untouched"));
  }
#ifndef Q_OS_WIN
  // On a file system that ignores case "Login.gpg" is the entry itself; on
  // one that does not, a hard link stands in for that.
  const QString respelled = tmpDir.path() + "/Login.gpg";
  if (!QFileInfo::exists(respelled)) {
    QCOMPARE(::link(QFile::encodeName(entry).constData(),
                    QFile::encodeName(respelled).constData()),
             0);
  }
  QString why;
  QCOMPARE(pass.resolveMoveDestination(entry, respelled, false, &why),
           respelled);
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // Another entry whose name differs in case only is not the entry.
  const QString cased = tmpDir.path() + "/LOGIN.gpg";
  if (!QFileInfo::exists(cased)) {
    QFile file(cased);
    QVERIFY(file.open(QFile::WriteOnly));
    file.write("another");
    file.close();
    QVERIFY(pass.resolveMoveDestination(entry, cased, false, &why).isEmpty());
    QVERIFY2(why.contains(QStringLiteral("already exists")), qPrintable(why));
    why.clear();
  }

  const QString linked = tmpDir.path() + "/other.gpg";
  QCOMPARE(::link(QFile::encodeName(entry).constData(),
                  QFile::encodeName(linked).constData()),
           0);
  QVERIFY(pass.resolveMoveDestination(entry, linked, false, &why).isEmpty());
  QVERIFY2(why.contains(QStringLiteral("already exists")), qPrintable(why));

  // A link that points nowhere is something at that name too, and no
  // entry: a Yes to replacing an entry does not cover it.
  const QString dangling = tmpDir.path() + "/dangling.gpg";
  QVERIFY(QFile::link(QStringLiteral("nowhere"), dangling));
  for (const bool force : {false, true}) {
    why.clear();
    QVERIFY(
        pass.resolveMoveDestination(entry, dangling, force, &why).isEmpty());
    QVERIFY2(why.contains(QStringLiteral("already exists")), qPrintable(why));
  }
#endif
}

void tst_util::imitatePassResolveMoveDestinationNonExistent() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  QString destPath = tmpDir.path() + "/dest.gpg";
  QString result =
      pass.resolveMoveDestination("/non/existent/path.gpg", destPath, false);
  QVERIFY2(result.isEmpty(), "Should return empty for non-existent source");
}

// A neighbouring file whose name ends in ".GPG" (another case) is a different
// name, not the ".gpg" entry. A forced drop onto it must not be respelled to
// the real ".gpg" entry, which the move would then overwrite.
void tst_util::imitatePassResolveMoveDestinationUppercaseGpgNeighbour() {
  ImitatePass pass;
  QTemporaryDir tmpDir;
  const QString srcPath = tmpDir.path() + "/second.gpg";
  {
    QFile src(srcPath);
    QVERIFY(src.open(QFile::WriteOnly));
    src.write("src");
  }
  const QString neighbour = tmpDir.path() + "/login.GPG";
  {
    QFile n(neighbour);
    QVERIFY(n.open(QFile::WriteOnly));
    n.write("neighbour");
  }

  // The user confirmed overwriting login.GPG (force=true).
  const QString result = pass.resolveMoveDestination(srcPath, neighbour, true);
  QVERIFY2(result != tmpDir.path() + "/login.gpg",
           "a drop onto login.GPG must not target the real login.gpg entry");
  QCOMPARE(result, neighbour + ".gpg");
}

void tst_util::getRecipientListBasic() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("ABCDEF12\n34567890\n");
  file.close();

  QStringList recipients = Pass::getRecipientList(passStore, passStore);
  QCOMPARE(recipients.size(), 2);
  QCOMPARE(recipients[0], QString("ABCDEF12"));
  QCOMPARE(recipients[1], QString("34567890"));
}

void tst_util::getRecipientListEmpty() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.close();

  QStringList recipients = Pass::getRecipientList(passStore, passStore);
  QVERIFY(recipients.isEmpty());
}

void tst_util::getRecipientListWithComments() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("ABCDEF12\n# comment\n34567890\n");
  file.close();

  QStringList recipients = Pass::getRecipientList(passStore, passStore);
  QCOMPARE(recipients.size(), 2);
  QVERIFY(!recipients.contains("# comment"));
  QVERIFY(!recipients.contains("comment"));
}

void tst_util::getRecipientListInvalidKeyId() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("ABCDEF12\ninvalid\n0xABCDEF123456789012\n<a@b>\nuser@qtpass@"
             "example.org\n");
  file.close();

  QStringList recipients = Pass::getRecipientList(passStore, passStore);
  // "invalid" is a perfectly good user-ID substring for gpg; pass keeps it and
  // so must we — dropping it here would erase it on the next .gpg-id rewrite.
  QVERIFY(recipients.contains("invalid"));
  QVERIFY(recipients.contains("ABCDEF12"));
  QVERIFY(recipients.contains("0xABCDEF123456789012"));
  QVERIFY(recipients.contains("user@qtpass@example.org"));
}

void tst_util::getRecipientListKeepsEveryGpgSelector() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  // A v6 (64 hex) fingerprint, a plain user ID with spaces, an exact-match
  // user ID and a v4 fingerprint with 0x prefix are all valid gpg selectors.
  const QString v6Fingerprint = QString(64, 'a');
  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write((v6Fingerprint + "\n").toUtf8());
  file.write("Alice Example\n");
  file.write("=Bob Example <bob@example.com>\n");
  file.write(
      "0x0123456789abcdef0123456789abcdef01234567  # trailing comment\n");
  file.write("-r\n"); // would be parsed as an option, must go
  file.write("--list-secret-keys\n");
  file.close();

  QStringList recipients = Pass::getRecipientList(passStore, passStore);
  QStringList expected = {v6Fingerprint, "Alice Example",
                          "=Bob Example <bob@example.com>",
                          "0x0123456789abcdef0123456789abcdef01234567"};
  QCOMPARE(recipients, expected);
}

void tst_util::isValidKeyIdBasic() {
  QVERIFY(Util::isValidKeyId("ABCDEF12"));
  QVERIFY(Util::isValidKeyId("abcdef12"));
  QVERIFY(Util::isValidKeyId("0123456789ABCDEF"));
  QVERIFY(Util::isValidKeyId("0123456789abcdef"));
}

void tst_util::isValidKeyIdWith0xPrefix() {
  QVERIFY(Util::isValidKeyId("0xABCDEF12"));
  QVERIFY(Util::isValidKeyId("0XABCDEF12"));
  QVERIFY(Util::isValidKeyId("0xabcdef12"));
  QVERIFY(Util::isValidKeyId("0Xabcdef12"));
  QVERIFY(Util::isValidKeyId("0x0123456789ABCDEF"));
}

void tst_util::isValidKeyIdWithEmail() {
  QVERIFY(Util::isValidKeyId("<a@b>"));
  QVERIFY(Util::isValidKeyId("user@qtpass@example.org"));
  QVERIFY(Util::isValidKeyId("/any/text/here"));
  QVERIFY(Util::isValidKeyId("#anything"));
  QVERIFY(Util::isValidKeyId("&anything"));
}

void tst_util::isValidKeyIdUserIdSelectors() {
  // Everything gpg accepts after -r must be accepted here; content heuristics
  // used to reject these and they were then erased from .gpg-id.
  QVERIFY(Util::isValidKeyId(QString(64, 'a'))); // v6 fingerprint
  QVERIFY(Util::isValidKeyId("0x" + QString(64, 'A')));
  QVERIFY(Util::isValidKeyId("Alice Example")); // plain user ID
  QVERIFY(Util::isValidKeyId("=Alice Example <alice@example.com>"));
  QVERIFY(Util::isValidKeyId("short"));
  QVERIFY(Util::isValidKeyId("name+tag!"));
}

void tst_util::isValidKeyIdInvalid() {
  QVERIFY(!Util::isValidKeyId(""));
  // A leading dash would be parsed as a gpg option in the positional
  // --list-keys call, so it is the one shape that is refused.
  QVERIFY(!Util::isValidKeyId("-"));
  QVERIFY(!Util::isValidKeyId("-r"));
  QVERIFY(!Util::isValidKeyId("--list-secret-keys"));
}

void tst_util::getGpgIdPathBasic() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString gpgIdFile = passStore + "/.gpg-id";

  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("ABCDEF12\n");
  file.close();

  QString path = QDir::cleanPath(Pass::getGpgIdPath(passStore, passStore));
  QString expected = QDir::cleanPath(gpgIdFile);
  QVERIFY2(path == expected,
           qPrintable(QString("Expected %1, got %2").arg(expected, path)));
}

void tst_util::getGpgIdPathSubfolder() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();
  QString subfolder = passStore + "/subfolder";
  QString gpgIdFile = subfolder + "/.gpg-id";

  QVERIFY(QDir().mkdir(subfolder));
  QFile file(gpgIdFile);
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("ABCDEF12\n");
  file.close();

  QString path = QDir::cleanPath(
      Pass::getGpgIdPath(subfolder + "/password.gpg", passStore));
  QString expected = QDir::cleanPath(gpgIdFile);
  QVERIFY2(path == expected,
           qPrintable(QString("Expected %1, got %2").arg(expected, path)));

  // In a folder that does not exist yet (a new entry's, a move's target):
  // the nearest list above it, as pass finds it, not the store root's.
  QFile rootList(passStore + "/.gpg-id");
  QVERIFY(rootList.open(QIODevice::WriteOnly));
  rootList.write("ROOT0000\n");
  rootList.close();
  path = QDir::cleanPath(
      Pass::getGpgIdPath(subfolder + "/new/deeper/password.gpg", passStore));
  QVERIFY2(path == expected,
           qPrintable(QString("Expected %1, got %2").arg(expected, path)));
  path = QDir::cleanPath(
      Pass::getGpgIdPath(subfolder + "/new/deeper/", passStore));
  QVERIFY2(path == expected,
           qPrintable(QString("Expected %1, got %2").arg(expected, path)));
}

/**
 * @brief "/store-other" is not inside "/store": its .gpg-id must never be
 *        taken for the store's, whether the store is given with or without
 *        a trailing separator, and a relative name still resolves inside.
 */
void tst_util::getGpgIdPathSiblingStoreIsOutside() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const QString store = tempDir.path() + "/store";
  const QString sibling = tempDir.path() + "/store-other";
  QVERIFY(QDir().mkpath(store + "/sub"));
  QVERIFY(QDir().mkpath(sibling + "/sub"));
  for (const QString &path : {store + "/.gpg-id", sibling + "/.gpg-id"}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("KEY\n");
  }
  const QString expected = QDir::cleanPath(store + "/.gpg-id");
  for (const QString &given : {store, store + "/"}) {
    QCOMPARE(QDir::cleanPath(
                 Pass::getGpgIdPath(sibling + "/sub/password.gpg", given)),
             expected);
    QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(sibling, given)), expected);
    QCOMPARE(QDir::cleanPath(
                 Pass::getGpgIdPath(QStringLiteral("sub/password.gpg"), given)),
             expected);
    QCOMPARE(
        QDir::cleanPath(Pass::getGpgIdPath(store + "/sub/password.gpg", given)),
        expected);
  }
#ifdef Q_OS_WIN
  // The file system does not care about case; a store configured in another
  // case than the tree reports must still find its nested .gpg-id.
  {
    QFile f(store + "/sub/.gpg-id");
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("SUBKEY\n");
  }
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(store + "/sub/password.gpg",
                                              store.toUpper())),
           QDir::cleanPath(store + "/sub/.gpg-id"));
#endif
}

/**
 * @brief Naming a folder, with the separator the tree appends or as an
 *        existing directory, asks for the folder's own list; naming an entry
 *        in it asks for the same. cleanPath() in #1857 had taken the
 *        separator off and made "sub/" resolve to the parent's list.
 */
void tst_util::getGpgIdPathOfAFolderIsTheFoldersOwn() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const QString store = tempDir.path();
  QVERIFY(QDir().mkpath(store + "/sub"));
  for (const QString &path : {store + "/.gpg-id", store + "/sub/.gpg-id"}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("KEY\n");
  }
  const QString own = QDir::cleanPath(store + "/sub/.gpg-id");
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(store + "/sub/", store)), own);
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(store + "/sub", store)), own);
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(store + "/sub/x.gpg", store)),
           own);
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(QStringLiteral("sub/"), store)),
           own);
  QCOMPARE(
      QDir::cleanPath(Pass::getGpgIdPath(QStringLiteral("sub/new.gpg"), store)),
      own);
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(store + "/", store)),
           QDir::cleanPath(store + "/.gpg-id"));
}

void tst_util::getGpgIdPathNotFound() {
  QTemporaryDir tempDir;
  QString passStore = tempDir.path();

  QString path = QDir::cleanPath(
      Pass::getGpgIdPath(passStore + "/nonexistent", passStore));
  QString expected = QDir::cleanPath(passStore + "/.gpg-id");
  QVERIFY2(path == expected,
           qPrintable(QString("Expected %1, got %2").arg(expected, path)));
}

// Tests for findBinaryInPath - verifies it correctly locates executables in
// PATH.

void tst_util::findBinaryInPathReturnedPathIsAbsolute() {
  // Verify that the returned path is absolute, not a relative fragment.
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd.exe");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  QString result = Util::findBinaryInPath(binaryName);
  QVERIFY2(!result.isEmpty(), "Should find a standard shell");
  QFileInfo fi(result);
  QVERIFY2(
      fi.isAbsolute(),
      qPrintable(
          QStringLiteral("Returned path '%1' must be absolute").arg(result)));
}

void tst_util::findBinaryInPathReturnedPathIsExecutable() {
  // Verify the returned path satisfies the isExecutable() check that guards
  // the assignment inside the loop.
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd.exe");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  QString result = Util::findBinaryInPath(binaryName);
  QVERIFY2(!result.isEmpty(), "Should find a standard shell");
  QFileInfo fi(result);
  QVERIFY2(
      fi.isExecutable(),
      qPrintable(
          QStringLiteral("Returned path '%1' must be executable").arg(result)));
}

void tst_util::findBinaryInPathMultipleKnownBinaries() {
  // Test finding multiple common binaries in PATH.
#ifndef Q_OS_WIN
  const QStringList binaries = {QStringLiteral("sh"), QStringLiteral("ls"),
                                QStringLiteral("cat")};
  for (const QString &bin : binaries) {
    QString result = Util::findBinaryInPath(bin);
    QVERIFY2(!result.isEmpty(),
             qPrintable(QStringLiteral("Should find '%1' in PATH").arg(bin)));
    QVERIFY2(result.contains(bin),
             qPrintable(QStringLiteral("Result '%1' should contain '%2'")
                            .arg(result, bin)));
    QVERIFY2(
        QFileInfo(result).isExecutable(),
        qPrintable(
            QStringLiteral("Result '%1' should be executable").arg(result)));
  }
#else
  QSKIP("Non-Windows binary list not applicable on Windows");
#endif
}

void tst_util::findBinaryInPathConsistency() {
  // Calling findBinaryInPath twice for the same binary must return the same
  // result, confirming the loop does not corrupt state across calls.
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd.exe");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  QString first = Util::findBinaryInPath(binaryName);
  QString second = Util::findBinaryInPath(binaryName);
  QVERIFY2(!first.isEmpty(), "First call should find the binary");
  QCOMPARE(first, second);
}

void tst_util::findBinaryInPathResultContainsBinaryName() {
  // The returned absolute path must end with (or at least contain) the
  // binary name, ruling out any off-by-one concatenation artefact.
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  QString result = Util::findBinaryInPath(binaryName);
  QVERIFY2(!result.isEmpty(), "Should find the binary");
  QVERIFY2(
      result.endsWith(binaryName) ||
          result.endsWith(binaryName + QStringLiteral(".exe")),
      qPrintable(QStringLiteral("Path '%1' should end with binary name '%2'")
                     .arg(result, binaryName)));
}

void tst_util::findBinaryInPathTempExecutableInTempDir() {
  // Avoid writing into real system PATH directories from tests.
  // A robust variant of this test requires refactoring Util::_env to allow
  // test-time PATH injection before first use.
  //
  // This test is skipped in restricted environments where writing to the "sh"
  // directory is not allowed. An alternative approach (QTemporaryDir + PATH
  // manipulation) doesn't work because Util::_env is cached on first use.
#ifndef Q_OS_WIN
  QString shPath = Util::findBinaryInPath(QStringLiteral("sh"));
  if (shPath.isEmpty()) {
    QSKIP("Cannot find 'sh' to determine a writable PATH directory");
  }
  const QString pathDir = QFileInfo(shPath).absolutePath();
  const QString uniqueName =
      QStringLiteral("qtpass_test_exec_") +
      QUuid::createUuid().toString().remove('{').remove('}');
  const QString uniquePath = pathDir + QDir::separator() + uniqueName;

  QFile exec(uniquePath);
  if (!exec.open(QIODevice::WriteOnly)) {
    QSKIP("Cannot write to the PATH directory containing 'sh' (need write "
          "access)");
  }
  const QByteArray scriptContent = QByteArrayLiteral("#!/bin/sh\n");
  const qint64 bytesWritten = exec.write(scriptContent);
  if (bytesWritten != scriptContent.size()) {
    exec.close();
    exec.remove();
    QVERIFY2(false, "Failed to write executable content");
  }
  exec.close();
  exec.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                      QFileDevice::ExeOwner);

  QString result = Util::findBinaryInPath(uniqueName);

  // Remove file before assertions so it is always cleaned up.
  const bool removed = QFile::remove(uniquePath);
  QVERIFY2(
      removed,
      qPrintable(
          QStringLiteral("Failed to clean up test file '%1'").arg(uniquePath)));

  QVERIFY2(!result.isEmpty(),
           "findBinaryInPath should locate the executable placed in a PATH "
           "directory");
  QVERIFY2(result.endsWith(uniqueName),
           qPrintable(QStringLiteral("Result '%1' should end with '%2'")
                          .arg(result, uniqueName)));
  QVERIFY2(QFileInfo(result).isAbsolute(), "Result must be an absolute path");
#else
  QSKIP("Temp-executable test is Unix-only");
#endif
}

void tst_util::buildClipboardMimeDataUnix() {
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  QMimeData *mime = buildClipboardMimeData(QStringLiteral("testpassword"));
  QVERIFY(mime != nullptr);
  QVERIFY2(mime->hasText(), "Mime data should contain text");
  QVERIFY2(mime->text() == "testpassword", "Text should match");
  QVERIFY2(mime->data("x-kde-passwordManagerHint") == QByteArray("secret"),
           "Linux and the BSDs should set the KDE password hint");
  delete mime;
#else
  QSKIP("Test for Unix systems other than macOS");
#endif
}

void tst_util::buildClipboardMimeDataWindows() {
#ifdef Q_OS_WIN
  QMimeData *mime = buildClipboardMimeData(QStringLiteral("testpassword"));
  QVERIFY(mime != nullptr);
  QVERIFY2(mime->hasText(), "Mime data should contain text");
  QVERIFY2(mime->text() == "testpassword", "Text should match");
  QByteArray excl = mime->data("ExcludeClipboardContentFromMonitorProcessing");
  QVERIFY2(excl.size() == 4, "Windows ExcludeClipboard should be 4 bytes");
  QVERIFY2(excl == dwordBytes(1), "Windows ExcludeClipboard should be DWORD 1");
  QVERIFY(mime->hasFormat("ExcludeClipboardContentFromMonitorProcessing"));
  QVERIFY(mime->hasFormat("CanIncludeInClipboardHistory"));
  QVERIFY(mime->hasFormat("CanUploadToCloudClipboard"));
  QByteArray canHistory = mime->data("CanIncludeInClipboardHistory");
  QVERIFY2(canHistory.size() == 4,
           "CanIncludeInClipboardHistory should be 4 bytes");
  QVERIFY2(canHistory == dwordBytes(0),
           "CanIncludeInClipboardHistory should be DWORD 0");
  QByteArray cloudClip = mime->data("CanUploadToCloudClipboard");
  QVERIFY2(cloudClip.size() == 4,
           "CanUploadToCloudClipboard should be 4 bytes");
  QVERIFY2(cloudClip == dwordBytes(0),
           "CanUploadToCloudClipboard should be DWORD 0");
  delete mime;
#else
  QSKIP("Windows-only test");
#endif
}

void tst_util::buildClipboardMimeDataDword() {
#ifdef Q_OS_WIN
  QByteArray zero = dwordBytes(0);
  QVERIFY2(zero.size() == 4, "DWORD should be 4 bytes");
  QVERIFY2(zero.at(0) == char(0), "DWORD 0 should be 0x00");
  QVERIFY2(zero.at(1) == char(0), "DWORD 0 should be 0x00");
  QVERIFY2(zero.at(2) == char(0), "DWORD 0 should be 0x00");
  QVERIFY2(zero.at(3) == char(0), "DWORD 0 should be 0x00");

  QByteArray one = dwordBytes(1);
  QVERIFY2(one.size() == 4, "DWORD should be 4 bytes");
  QVERIFY2(one.at(0) == char(1), "DWORD 1 should be 0x01");
  QVERIFY2(one.at(1) == char(0), "DWORD 1 should be 0x00");
  QVERIFY2(one.at(2) == char(0), "DWORD 1 should be 0x00");
  QVERIFY2(one.at(3) == char(0), "DWORD 1 should be 0x00");
#else
  QSKIP("Windows-only test");
#endif
}

void tst_util::buildClipboardMimeDataMac() {
#ifdef Q_OS_MAC
  QMimeData *mime = buildClipboardMimeData(QStringLiteral("testpassword"));
  QVERIFY(mime != nullptr);
  QVERIFY2(mime->hasText(), "Mime data should contain text");
  QVERIFY2(mime->text() == "testpassword", "Text should match");
  QVERIFY2(mime->hasFormat("application/x-nspasteboard-concealed-type"),
           "macOS should have concealed type format");
  QVERIFY2(mime->data("application/x-nspasteboard-concealed-type") ==
               QByteArray(),
           "macOS concealed type should be empty");
  delete mime;
#else
  QSKIP("macOS-only test");
#endif
}

void tst_util::utilRegexEnsuresGpg() {
  const QRegularExpression &rex = Util::endsWithGpg();
  QVERIFY2(rex.isValid(), "Regex should be valid");
  QVERIFY2(rex.match("file.gpg").hasMatch(), "Should match .gpg extension");
  QVERIFY2(!rex.match("file.txt").hasMatch(), "Should not match .txt");
  QVERIFY2(!rex.match("test.gpgx").hasMatch(), "Should not match .gpgx");
}

void tst_util::utilRegexProtocol() {
  const QRegularExpression &rex = Util::protocolRegex();
  QVERIFY2(rex.isValid(), "Protocol regex should be valid");
  QVERIFY2(rex.match("http://example.com").hasMatch(), "Should match http://");
  QVERIFY2(rex.match("https://secure.com").hasMatch(), "Should match https://");
  QVERIFY2(rex.match("ssh://host").hasMatch(), "Should match ssh://");
  QVERIFY2(!rex.match("://no-protocol").hasMatch(), "Should not match invalid");

  // The URL ends at any whitespace, not only at a literal space: in
  // multi-line text (pass file bodies, gpg stderr) the line break after a
  // URL must never become part of the captured URL.
  QCOMPARE(rex.match("https://example.org\nusername: foo").captured(1),
           QStringLiteral("https://example.org"));
  QCOMPARE(rex.match("https://example.org\n").captured(1),
           QStringLiteral("https://example.org"));
  QCOMPARE(rex.match("https://example.org\r\nnext").captured(1),
           QStringLiteral("https://example.org"));
  QCOMPARE(rex.match("https://example.org\tnext").captured(1),
           QStringLiteral("https://example.org"));
}

void tst_util::isLaunchableWebUrlAccepts() {
  const QStringList accepted = {
      QStringLiteral("https://example.com"),
      QStringLiteral("http://example.com"),
      QStringLiteral("https://example.com/path?q=1#frag"),
      QStringLiteral("https://nas.local:8080"),
      QStringLiteral("  https://example.com  "), // surrounding whitespace
      QStringLiteral("HTTPS://example.com"),     // scheme case-insensitive
      QStringLiteral("HtTp://Example.com"),
  };
  for (const QString &url : accepted) {
    QVERIFY2(
        Util::isLaunchableWebUrl(url),
        qPrintable(QStringLiteral("expected launchable web URL: %1").arg(url)));
  }
}

void tst_util::isLaunchableWebUrlRejects() {
  QVERIFY2(!Util::isLaunchableWebUrl(""), "empty");
  QVERIFY2(!Util::isLaunchableWebUrl("   "), "whitespace only");
  // Scheme-less inputs must be rejected (no auto-prefixing).
  QVERIFY2(!Util::isLaunchableWebUrl("www.example.com"), "scheme-less");
  QVERIFY2(!Util::isLaunchableWebUrl("example.com"), "bare host");
  // Non-web schemes the launcher must never hand to the OS.
  QVERIFY2(!Util::isLaunchableWebUrl("file:///etc/passwd"), "file");
  QVERIFY2(!Util::isLaunchableWebUrl("javascript:alert(1)"), "javascript");
  QVERIFY2(!Util::isLaunchableWebUrl("data:text/html,<b>x</b>"), "data");
  QVERIFY2(!Util::isLaunchableWebUrl("ftp://host/file"), "ftp");
  QVERIFY2(!Util::isLaunchableWebUrl("ssh://host"), "ssh");
  QVERIFY2(!Util::isLaunchableWebUrl("webdav://host"), "webdav");
  // Embedded credentials leak into browser history.
  QVERIFY2(!Util::isLaunchableWebUrl("https://user:pass@example.com"), "creds");
  // Missing host.
  QVERIFY2(!Util::isLaunchableWebUrl("https://"), "no host");
  // Control-character injection.
  QVERIFY2(!Util::isLaunchableWebUrl("https://example.com\r\nHost: evil"),
           "CRLF");
  QVERIFY2(
      !Util::isLaunchableWebUrl(QString("https://e.com") + QChar(0) + ".com"),
      "NUL");
}

/**
 * @brief QUrl normalises the host in time quadratic in combining marks out
 * of canonical order: a host of thousands of them is refused before QUrl
 * sees it (scan finding ANT-2026-IQ1GNHQA). A host of 253 characters with a
 * port, and a long path or query, are still web addresses.
 */
void tst_util::isLaunchableWebUrlBoundsTheHostItNormalises() {
  const QString marks =
      QString(20000, QChar(0x0301)) + QString(20000, QChar(0x0323));
  QElapsedTimer timer;
  timer.start();
  QVERIFY(!Util::isLaunchableWebUrl("https://a" + marks + ".example/"));
  QVERIFY(!Util::isLaunchableWebUrl("http://a" + marks + ".example?q"));
  // QUrl finds an authority after a bare "//" too, and the first "://" in
  // the text need not be where it starts.
  QVERIFY(!Util::isLaunchableWebUrl("//a" + marks + ".example/"));
  QVERIFY(!Util::isLaunchableWebUrl("//a" + marks + "/x://y"));
  QVERIFY(!Util::isLaunchableWebUrl("h-t.t+p2://a" + marks));
  QVERIFY2(timer.elapsed() < 1000,
           qPrintable(QString::number(timer.elapsed())));

  QString host;
  while (host.size() < 253) {
    host += QStringLiteral("abcdefghi.");
  }
  host = host.left(249) + QStringLiteral(".org");
  QCOMPARE(host.size(), 253);
  QVERIFY(Util::isLaunchableWebUrl("https://" + host + ":65535/"));
  QVERIFY(!Util::isLaunchableWebUrl("https://x" + host + ":65535/"));
  const QString longPath = QString(20000, QLatin1Char('p'));
  QVERIFY(Util::isLaunchableWebUrl("https://example.org/" + longPath));
  QVERIFY(Util::isLaunchableWebUrl("https://example.org?" + longPath));
  QVERIFY(Util::isLaunchableWebUrl("https://example.org#" + longPath));
}

void tst_util::linkifyUrlsLinksLaunchableWebUrls() {
  bool linked = false;
  // Plain text without a URL is escaped and reported as not linked.
  QCOMPARE(Util::linkifyUrls("a<b & c", &linked),
           QStringLiteral("a&lt;b &amp; c"));
  QVERIFY(!linked);
  QCOMPARE(Util::linkifyUrls(""), QString());

  // A launchable https URL becomes an anchor; the surrounding prose and the
  // URL itself are HTML-escaped exactly once.
  QCOMPARE(
      Util::linkifyUrls("see https://example.org/?a=1&b=2 & more", &linked),
      QStringLiteral("see <a href=\"https://example.org/?a=1&amp;b=2\">"
                     "https://example.org/?a=1&amp;b=2</a> &amp; more"));
  QVERIFY(linked);

  // Two web URLs in one value both get linked.
  QCOMPARE(Util::linkifyUrls("http://a.example/ and https://b.example/x"),
           QStringLiteral("<a href=\"http://a.example/\">http://a.example/</a>"
                          " and <a href=\"https://b.example/x\">"
                          "https://b.example/x</a>"));

  // The optional out parameter may be omitted.
  QVERIFY(Util::linkifyUrls("https://example.org")
              .startsWith(QStringLiteral("<a href=")));

  // Multi-line input (pass file body shown as-is, gpg stderr): the URL on
  // its own line is linked and the line break stays outside the anchor, so
  // the caller's "\n" -> "<br />" replacement cannot corrupt the href.
  QCOMPARE(
      Util::linkifyUrls("url: https://example.org\nusername: foo", &linked),
      QStringLiteral("url: <a href=\"https://example.org\">"
                     "https://example.org</a>\nusername: foo"));
  QVERIFY(linked);
  const QString trailingNewline =
      Util::linkifyUrls("https://example.org\n", &linked);
  QVERIFY(linked);
  QCOMPARE(trailingNewline, QStringLiteral("<a href=\"https://example.org\">"
                                           "https://example.org</a>\n"));
  QCOMPARE(Util::linkifyUrls("https://example.org\r\nhttp://b.example/\tend"),
           QStringLiteral("<a href=\"https://example.org\">"
                          "https://example.org</a>\r\n"
                          "<a href=\"http://b.example/\">http://b.example/</a>"
                          "\tend"));
}

/// A link reads as the address it opens: an override earlier in the entry
/// (U+202E) cannot reverse it, and a URL that would not read as the address
/// it opens is not made a link.
void tst_util::linkifyUrlsLinksOnlyWhatReadsAsItOpens() {
  // An override earlier in the entry would draw the link reversed: with a
  // link in the text, bidi controls are shown as U+FFFD.
  bool linked = false;
  const QString reversed = Util::linkifyUrls(
      QStringLiteral("\u202Egnp.https://evil.example/x"), &linked);
  QVERIFY(linked);
  QCOMPARE(reversed,
           QStringLiteral("\uFFFDgnp.<a href=\"https://evil.example/x\">"
                          "https://evil.example/x</a>"));
  // Without a link, the text is left as it is (right-to-left text may use
  // them on purpose).
  QCOMPARE(Util::linkifyUrls(QStringLiteral("\u202Bnote\u202C")),
           QStringLiteral("\u202Bnote\u202C"));
  // A URL with a right-to-left letter, a control or a look-alike
  // (non-ASCII) host is not made a link at all.
  for (const QString &value :
       {QStringLiteral("https://ex\u00E4mple.org/"),
        QStringLiteral("https://example.org/\u05D0x"),
        QStringLiteral("https://example.org/a\u202Eb")}) {
    linked = true;
    const QString html = Util::linkifyUrls(value, &linked);
    QVERIFY2(!linked, qPrintable(value));
    QVERIFY2(!html.contains(QStringLiteral("<a href=")), qPrintable(html));
  }
}

/// Characters that change how the text around them reads are shown as
/// U+FFFD; tabs, the marks right-to-left text uses and (when asked) line
/// feeds stay.
void tst_util::displayableShowsWhatTurnsTheTextAround() {
  const QChar fffd(QChar::ReplacementCharacter);
  for (const char16_t u : {0x01, 0x7f, 0x85, 0x9c, 0x2028, 0x2029, 0x202a,
                           0x202e, 0x2066, 0x2069}) {
    const QString in = QStringLiteral("a") + QChar(u) + QStringLiteral("b");
    QCOMPARE(Util::displayable(in),
             QStringLiteral("a") + fffd + QStringLiteral("b"));
  }
  const QString kept = QStringLiteral("a\tb") + QChar(0x200E) + QChar(0x200F) +
                       QChar(0x05D0) + QChar(0x0627);
  QCOMPARE(Util::displayable(kept), kept);
  QCOMPARE(Util::displayable(QStringLiteral("one\ntwo")),
           QStringLiteral("one\ntwo"));
  QCOMPARE(Util::displayable(QStringLiteral("one\ntwo"), false),
           QStringLiteral("one") + fffd + QStringLiteral("two"));
  // A Windows line end (tool output quoted in a message) stays; a carriage
  // return on its own does not.
  QCOMPARE(Util::displayable(QStringLiteral("one\r\ntwo")),
           QStringLiteral("one\r\ntwo"));
  QCOMPARE(Util::displayable(QStringLiteral("one\rtwo")),
           QStringLiteral("one") + fffd + QStringLiteral("two"));
  QCOMPARE(Util::displayable(QStringLiteral("one\r\ntwo"), false),
           QStringLiteral("one") + fffd + fffd + QStringLiteral("two"));
}

void tst_util::linkifyUrlsLeavesNonWebUrlsAsText() {
  // Anything Util::isLaunchableWebUrl() rejects must not become clickable:
  // the browsers showing this HTML open external links on click.
  const QStringList rejected = {
      QStringLiteral("ssh://user:pass@host"),
      QStringLiteral("ftp://host"),
      QStringLiteral("sftp://backup.example.org/srv"),
      QStringLiteral("webdav://files.example.org/dav"),
      QStringLiteral("https://user:pass@example.com/"),
      QStringLiteral("http://user@example.com/"),
  };
  for (const QString &value : rejected) {
    bool linked = true;
    const QString html = Util::linkifyUrls(value, &linked);
    QVERIFY2(!linked, qPrintable(QStringLiteral("must not link: ") + value));
    QCOMPARE(html, value.toHtmlEscaped());
    QVERIFY2(!html.contains(QStringLiteral("<a href=")),
             qPrintable(QStringLiteral("no anchor expected for: ") + value));
  }

  // Mixed content: only the https URL is an anchor, the ssh URL stays text.
  bool linked = false;
  const QString html = Util::linkifyUrls(
      "web https://example.org/ shell ssh://user:pass@host end", &linked);
  QVERIFY(linked);
  QCOMPARE(html,
           QStringLiteral("web <a href=\"https://example.org/\">"
                          "https://example.org/</a> shell ssh://user:pass@host "
                          "end"));
}

/**
 * @brief Qt's layout never finishes a wrapped line with 65536 spaces in a
 * row, so text shown with its white space kept has each run cut to
 * Util::kMaxSpaceRun. Every white space Qt counts in such a run counts here;
 * a tab or a line feed ends one; shorter runs and the text around are kept.
 */
/**
 * @brief A run of more than Util::kMaxUnbrokenRun characters without white
 *        space makes a widget wrap anywhere (scan finding ANT-2026-0RRSZ1YR);
 *        white space ends a run, a no-break space does not.
 */
void tst_util::hasLongUnbrokenRunCountsRunsBetweenSpaces() {
  const qsizetype max = Util::kMaxUnbrokenRun;
  QVERIFY(!Util::hasLongUnbrokenRun(QString(max, QLatin1Char('a'))));
  QVERIFY(Util::hasLongUnbrokenRun(QString(max + 1, QLatin1Char('a'))));
  QVERIFY(Util::hasLongUnbrokenRun(QStringLiteral("x y ") +
                                   QString(max + 1, QLatin1Char('a'))));
  for (const QChar space : {QChar(u' '), QChar(u'\t'), QChar(u'\n')}) {
    QVERIFY(!Util::hasLongUnbrokenRun(QString(max, QLatin1Char('a')) + space +
                                      QString(max, QLatin1Char('a'))));
  }
  // Qt does not wrap at a no-break space, so it does not end a run.
  for (const QChar noBreak : {QChar(0x00A0), QChar(0x2007), QChar(0x202F)}) {
    QVERIFY2(Util::hasLongUnbrokenRun(QString(max, QLatin1Char('a')) + noBreak +
                                      QString(max, QLatin1Char('a'))),
             qPrintable(QString::number(noBreak.unicode(), 16)));
  }
  QVERIFY(!Util::hasLongUnbrokenRun(QString()));
}

/**
 * @brief A store name is shown on one line of at most kMaxShownName
 *        characters, cut in the middle, never inside a surrogate pair: a
 *        label sizes its window (scan finding ANT-2026-MRD4LUFB).
 */
void tst_util::shownNameIsOneBoundedLine() {
  QCOMPARE(Util::shownName(QStringLiteral("work/bank")),
           QStringLiteral("work/bank"));
  QCOMPARE(Util::shownName(QStringLiteral("a\tb")), QStringLiteral("a b"));
  const QString broken = Util::shownName(QStringLiteral("a\nb\u2028c\u2029d"));
  QVERIFY(!broken.contains(QLatin1Char('\n')));
  QVERIFY(!broken.contains(QChar(0x2028)));
  QVERIFY(!broken.contains(QChar(0x2029)));
  const qsizetype max = Util::kMaxShownName;
  QCOMPARE(Util::shownName(QString(max, QLatin1Char('w'))).size(), max);
  const QString cut = Util::shownName(QStringLiteral("head") +
                                      QString(60000, QLatin1Char('W')) +
                                      QStringLiteral("tail"));
  QVERIFY2(cut.size() <= max, qPrintable(QString::number(cut.size())));
  QVERIFY(cut.startsWith(QStringLiteral("head")));
  QVERIFY(cut.endsWith(QStringLiteral("tail")));
  QVERIFY(cut.contains(QChar(0x2026)));
  // A pair at either cut stays whole.
  const QString key = QStringLiteral("\U0001F511");
  const QString pairs = QString(max / 3 - 1, QLatin1Char('h')) + key +
                        QString(500, QLatin1Char('m')) + key +
                        QString(max - max / 3 - 3, QLatin1Char('t'));
  const QString shown = Util::shownName(pairs);
  for (qsizetype i = 0; i < shown.size(); ++i) {
    if (shown.at(i).isHighSurrogate()) {
      QVERIFY(i + 1 < shown.size() && shown.at(i + 1).isLowSurrogate());
    }
    if (shown.at(i).isLowSurrogate()) {
      QVERIFY(i > 0 && shown.at(i - 1).isHighSurrogate());
    }
  }
  QCOMPARE(Util::shownName(QString(50, QLatin1Char('x')), 10).size(), 10);
  // Too short for two ends and an ellipsis: the head, never half a pair.
  QCOMPARE(Util::shownName(QStringLiteral("abc"), 2), QStringLiteral("ab"));
  QCOMPARE(Util::shownName(QStringLiteral("abc"), 1), QStringLiteral("a"));
  QCOMPARE(Util::shownName(QStringLiteral("abc"), 0), QString());
  QCOMPARE(Util::shownName(QStringLiteral("abc"), -1), QString());
  QCOMPARE(Util::shownName(QStringLiteral("a") + key, 2), QStringLiteral("a"));
  // A tooltip shows markup as written.
  QTextDocument shownTip;
  const QString tip =
      Util::plainToolTip(QStringLiteral("<img src=/dev/zero>&\na  b"));
  QVERIFY2(!tip.contains(QStringLiteral("<img")), qPrintable(tip));
  shownTip.setHtml(tip);
  QCOMPARE(shownTip.toPlainText(),
           QStringLiteral("<img src=/dev/zero>&\uFFFDa  b"));
}

void tst_util::boundSpaceRunsCutsOnlyLongRuns() {
  const qsizetype max = Util::kMaxSpaceRun;
  const QString keep = QStringLiteral("a") + QString(max, QLatin1Char(' ')) +
                       QStringLiteral("b\t") + QString(max, QLatin1Char(' ')) +
                       QStringLiteral("\t") + QString(max, QLatin1Char(' ')) +
                       QStringLiteral("\n") + QString(max, QLatin1Char(' '));
  QCOMPARE(Util::boundSpaceRuns(keep), keep);
  QCOMPARE(Util::boundSpaceRuns(QString()), QString());

  QCOMPARE(Util::boundSpaceRuns(
               QStringLiteral("a") + QString(70000, QLatin1Char(' ')) +
               QStringLiteral("b") + QString(max + 1, QLatin1Char(' '))),
           QStringLiteral("a") + QString(max, QLatin1Char(' ')) +
               QStringLiteral("b") + QString(max, QLatin1Char(' ')));

  // Ideographic and em spaces, \v and U+0085 make one run with spaces.
  QString mixed;
  const QList<QChar> spaces = {QChar(0x20), QChar(0x3000), QChar(0x2003),
                               QChar(0x0B), QChar(0x85)};
  for (qsizetype i = 0; i < 2 * max; ++i) {
    mixed += spaces.at(i % spaces.size());
  }
  QCOMPARE(Util::boundSpaceRuns(QStringLiteral("x") + mixed),
           QStringLiteral("x") + mixed.left(max));
}

void tst_util::utilRegexNewLines() {
  const QRegularExpression &rex = Util::newLinesRegex();
  QVERIFY2(rex.isValid(), "Newlines regex should be valid");
  QVERIFY2(rex.match("\n").hasMatch(), "Should match newline");
  QVERIFY2(rex.match("line1\nline2").hasMatch(),
           "Should match embedded newline");
}

// Tests targeting the const-ref refactor of findBinaryInPath.
// The PR changed the signature from findBinaryInPath(QString) to
// findBinaryInPath(const QString &). These tests verify that callers using
// const-qualified variables continue to work correctly.

void tst_util::findBinaryInPathWithConstQString() {
  // Pass a const-qualified variable to verify the const-ref signature compiles
  // and executes correctly.
#ifdef Q_OS_WIN
  const QString binaryName = QStringLiteral("cmd.exe");
#else
  const QString binaryName = QStringLiteral("sh");
#endif
  const QString result = Util::findBinaryInPath(binaryName);
  QVERIFY2(!result.isEmpty(),
           "findBinaryInPath should find shell with const QString& arg");
  QVERIFY2(result.contains(binaryName),
           "Result should contain the binary name");
  QVERIFY2(QFileInfo(result).isAbsolute(), "Returned path should be absolute");
}

void tst_util::findBinaryInPathEmptyString() {
  // Boundary case: passing an empty string should return an empty result
  // without crashing. This exercises the loop guard when 'binary' is empty.
  const QString result = Util::findBinaryInPath(QString());
  QVERIFY2(result.isEmpty(),
           "findBinaryInPath(\"\") should return empty QString");
}

void tst_util::findBinaryInPathStringLiteral() {
  // Passing a string literal directly (temporary, binds to const ref) must
  // work identically to passing a named variable.
#ifndef Q_OS_WIN
  const QString resultDirect = Util::findBinaryInPath("sh");
  const QString binaryName = QStringLiteral("sh");
  const QString resultNamed = Util::findBinaryInPath(binaryName);
  QVERIFY2(!resultDirect.isEmpty(),
           "findBinaryInPath with string literal should succeed");
  QCOMPARE(resultDirect, resultNamed);
#else
  QSKIP("Unix-only test");
#endif
}

#ifndef Q_OS_WIN
// Create an executable shell script `name` inside `dir`; returns its path.
static QString writeExecutable(const QString &dir, const QString &name) {
  const QString path = dir + QLatin1Char('/') + name;
  QFile exec(path);
  if (!exec.open(QIODevice::WriteOnly)) {
    return {};
  }
  exec.write(QByteArrayLiteral("#!/bin/sh\n"));
  exec.close();
  if (!exec.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                           QFileDevice::ExeOwner)) {
    return {};
  }
  return path;
}
#endif

void tst_util::findBinaryInPathSkipsDirectoryNamedLikeBinary() {
  // A directory is "executable" (searchable) on Unix, but it is not a binary.
  // The old hand-rolled PATH walk returned it; the lookup must skip it and
  // continue to the real executable later in the PATH.
#ifndef Q_OS_WIN
  QTemporaryDir first;
  QTemporaryDir second;
  QVERIFY(first.isValid());
  QVERIFY(second.isValid());
  const QString name = QStringLiteral("qtpass_dir_lookalike");
  QVERIFY(QDir(first.path()).mkdir(name));
  QVERIFY(QFileInfo(first.path() + QLatin1Char('/') + name).isExecutable());

  QVERIFY(Util::findBinaryInPath(name, {first.path()}).isEmpty());

  const QString real = writeExecutable(second.path(), name);
  QVERIFY(!real.isEmpty());
  QCOMPARE(Util::findBinaryInPath(name, {first.path(), second.path()}),
           QFileInfo(real).absoluteFilePath());
#else
  QSKIP("Unix-only test");
#endif
}

void tst_util::findBinaryInPathSkipsNonExecutableFile() {
#ifndef Q_OS_WIN
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString name = QStringLiteral("qtpass_not_executable");
  QFile plain(dir.path() + QLatin1Char('/') + name);
  QVERIFY(plain.open(QIODevice::WriteOnly));
  plain.close();
  QVERIFY(
      plain.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));

  QVERIFY(Util::findBinaryInPath(name, {dir.path()}).isEmpty());
#else
  QSKIP("Unix-only test");
#endif
}

void tst_util::findBinaryInPathEmptyEntriesDoNotResolveToCwd() {
  // POSIX shells treat an empty PATH entry ("::" or a leading/trailing ':')
  // as the current directory. QtPass must not: a binary that only exists in
  // the working directory is not "installed".
#ifndef Q_OS_WIN
  QTemporaryDir cwd;
  QVERIFY(cwd.isValid());
  const QString name = QStringLiteral("qtpass_cwd_only");
  const QString real = writeExecutable(cwd.path(), name);
  QVERIFY(!real.isEmpty());

  const QString previousCwd = QDir::currentPath();
  const auto restoreCwd =
      qScopeGuard([&previousCwd] { QDir::setCurrent(previousCwd); });
  QVERIFY(QDir::setCurrent(cwd.path()));

  QVERIFY(Util::findBinaryInPath(name, {QString()}).isEmpty());
  QVERIFY(Util::findBinaryInPath(name, {QString(), QString()}).isEmpty());
  QVERIFY(
      Util::findBinaryInPath(
          name,
          QStringLiteral("::/nonexistent-qtpass-dir:").split(QLatin1Char(':')))
          .isEmpty());
  // An explicit "." entry is a relative directory, not an empty one, and
  // does resolve against the working directory. Compare canonical paths:
  // QStandardPaths::findExecutable() resolves "." through QDir::current(),
  // which is the physical getcwd() path, while cwd.path() is the logical one.
  // They differ when the temp dir is reached through a symlink, as on macOS
  // where /var/folders is a symlink into /private/var.
  const QString dotHit = Util::findBinaryInPath(name, {QStringLiteral(".")});
  QVERIFY(!dotHit.isEmpty());
  QCOMPARE(QFileInfo(dotHit).canonicalFilePath(),
           QFileInfo(real).canonicalFilePath());
#else
  QSKIP("Unix-only test");
#endif
}

void tst_util::findBinaryInPathEmptySearchPathsFindsNothing() {
  // QStandardPaths::findExecutable() falls back to the process PATH when the
  // list is empty; the wrapper must not, otherwise PATH="" would still find
  // things.
#ifndef Q_OS_WIN
  const QString binaryName = QStringLiteral("sh");
  QVERIFY(!Util::findBinaryInPath(binaryName).isEmpty());
  QVERIFY(Util::findBinaryInPath(binaryName, {}).isEmpty());
  QVERIFY(Util::findBinaryInPath(binaryName, {QString()}).isEmpty());
  QVERIFY(
      Util::findBinaryInPath(QString(), {QStringLiteral("/bin")}).isEmpty());
#else
  QSKIP("Unix-only test");
#endif
}

void tst_util::findBinaryInPathSearchPathsRejectAbsoluteAndRelativePaths() {
  // QStandardPaths::findExecutable() returns an absolute name as-is without
  // looking at the directory list, and joins a relative one onto each entry,
  // so "../x" could escape it. The directory-list overload must only search
  // for bare names inside the supplied directories.
#ifndef Q_OS_WIN
  QTemporaryDir outside;
  QTemporaryDir trusted;
  QVERIFY(outside.isValid());
  QVERIFY(trusted.isValid());
  const QString name = QStringLiteral("qtpass-outside-tool");
  const QString tool = outside.filePath(name);
  {
    QFile f(tool);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nexit 0\n");
  }
  QVERIFY(QFile::setPermissions(tool, QFile::ReadOwner | QFile::WriteOwner |
                                          QFile::ExeOwner));
  // Sanity: the file is a valid executable when searched in its own dir.
  QCOMPARE(Util::findBinaryInPath(name, {outside.path()}), tool);

  // Absolute path: must not be returned when only "trusted" is searched.
  QVERIFY(Util::findBinaryInPath(tool, {trusted.path()}).isEmpty());
  // Relative path escaping the search directory via "..".
  const QString escape = QStringLiteral("../") +
                         QFileInfo(outside.path()).fileName() +
                         QLatin1Char('/') + name;
  QVERIFY(Util::findBinaryInPath(escape, {trusted.path()}).isEmpty());
  // Even a relative sub-path that would stay inside is not a bare name.
  QVERIFY(Util::findBinaryInPath(QStringLiteral("./") + name, {outside.path()})
              .isEmpty());

  // The PATH-based overload still accepts an explicit absolute path.
  QCOMPARE(Util::findBinaryInPath(tool), tool);
  QVERIFY(Util::findBinaryInPath(outside.filePath("missing-tool")).isEmpty());
#else
  QSKIP("Unix-only test");
#endif
}

void tst_util::setEnvVarAdds() {
  TestPass pass;
  pass.callSetEnvVar(QStringLiteral("TEST_KEY"), QStringLiteral("hello"));
  const QProcessEnvironment env = pass.environment();
  QVERIFY2(env.value(QStringLiteral("TEST_KEY")) == QStringLiteral("hello"),
           "setEnvVar should set key=value when absent");
}

void tst_util::setEnvVarUpdates() {
  TestPass pass;
  pass.callSetEnvVar(QStringLiteral("TEST_KEY"), QStringLiteral("first"));
  pass.callSetEnvVar(QStringLiteral("TEST_KEY"), QStringLiteral("second"));
  const QProcessEnvironment env = pass.environment();
  QCOMPARE(env.value(QStringLiteral("TEST_KEY")), QStringLiteral("second"));
}

void tst_util::setEnvVarRemoves() {
  TestPass pass;
  pass.callSetEnvVar(QStringLiteral("TEST_KEY"), QStringLiteral("value"));
  pass.callSetEnvVar(QStringLiteral("TEST_KEY"), QString());
  const QProcessEnvironment env = pass.environment();
  QVERIFY2(!env.contains(QStringLiteral("TEST_KEY")),
           "setEnvVar with empty value should remove the entry");
}

void tst_util::setEnvVarNoopOnMissingRemove() {
  TestPass pass;
  const QProcessEnvironment before = pass.environment();
  pass.callSetEnvVar(QStringLiteral("NONEXISTENT_KEY"), QString());
  QCOMPARE(pass.environment(), before);
}

/// A configured gpgHome that exists is what gpg gets as GNUPGHOME.
void tst_util::gpgHomeExportedWhenItExists() {
  QTemporaryDir home;
  QVERIFY2(home.isValid(), "temporary GPG home should be creatable");
  TestPass pass;
  AppSettings s;
  s.gpgHome = home.path();
  pass.init(s);
  QCOMPARE(pass.environment().value(QStringLiteral("GNUPGHOME")),
           QDir(home.path()).absolutePath());
}

/// Regression test for #1711: a gpgHome left behind by an old test run (the
/// directory is gone) must not be handed to gpg, which would fail every
/// decrypt with "No secret key"; the user is told and the default home is
/// used instead.
void tst_util::gpgHomeMissingFallsBackAndWarns() {
  QString gone;
  {
    QTemporaryDir dir;
    QVERIFY2(dir.isValid(), "temporary GPG home should be creatable");
    gone = dir.path();
  }
  QVERIFY2(!QDir(gone).exists(), "temporary directory should be gone");
  const QString inherited =
      QProcessEnvironment::systemEnvironment().value("GNUPGHOME");

  TestPass pass;
  QSignalSpy status(&pass, &Pass::statusMsg);
  AppSettings s;
  s.gpgHome = gone;
  QTest::ignoreMessage(QtWarningMsg, QRegularExpression("does not exist"));
  pass.init(s);
  const QProcessEnvironment env = pass.environment();
  if (inherited.isEmpty()) {
    QVERIFY2(!env.contains(QStringLiteral("GNUPGHOME")),
             "a missing gpgHome must not be exported");
  } else {
    QCOMPARE(env.value(QStringLiteral("GNUPGHOME")), inherited);
  }
  QCOMPARE(status.count(), 1);
  const QString message = status.at(0).at(0).toString();
  QVERIFY2(message.contains(gone), qPrintable(message));
  if (inherited.isEmpty()) {
    QVERIFY2(message.contains(QStringLiteral("default keyring")),
             qPrintable(message));
  } else {
    QVERIFY2(message.contains(inherited), qPrintable(message));
  }
}

/// Clearing gpgHome at runtime must not keep exporting the previous path.
void tst_util::gpgHomeClearedRestoresInheritedValue() {
  QTemporaryDir home;
  QVERIFY2(home.isValid(), "temporary GPG home should be creatable");
  const QString inherited =
      QProcessEnvironment::systemEnvironment().value("GNUPGHOME");
  TestPass pass;
  AppSettings s;
  s.gpgHome = home.path();
  pass.init(s);
  QCOMPARE(pass.environment().value(QStringLiteral("GNUPGHOME")),
           QDir(home.path()).absolutePath());
  s.gpgHome.clear();
  pass.init(s);
  const QProcessEnvironment env = pass.environment();
  if (inherited.isEmpty()) {
    QVERIFY2(!env.contains(QStringLiteral("GNUPGHOME")),
             "clearing gpgHome must stop exporting the previous path");
  } else {
    QCOMPARE(env.value(QStringLiteral("GNUPGHOME")), inherited);
  }
}

void tst_util::updateEnvSetsExpectedVars() {
  TestPass pass;
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  PassStoreGuard storeGuard(QtPassSettings::getPassStore());
  QtPassSettings::setPassStore(tmpDir.path());
  AppSettings s = QtPassSettings::load();
  pass.init(s);

  const QProcessEnvironment env = pass.environment();
  QVERIFY2(env.contains(QStringLiteral("PASSWORD_STORE_DIR")),
           "updateEnv should set PASSWORD_STORE_DIR");
  QCOMPARE(QDir::cleanPath(env.value(QStringLiteral("PASSWORD_STORE_DIR"))),
           QDir::cleanPath(tmpDir.path()));
  QVERIFY2(env.contains(QStringLiteral("PASSWORD_STORE_GENERATED_LENGTH")),
           "updateEnv should set PASSWORD_STORE_GENERATED_LENGTH");
  QVERIFY2(env.contains(QStringLiteral("PASSWORD_STORE_CHARACTER_SET")),
           "updateEnv should set PASSWORD_STORE_CHARACTER_SET");
}

void tst_util::updateEnvEmptyCustomCharsetFallsBackToAllChars() {
  TestPass pass;
  PasswordConfiguration original = QtPassSettings::getPasswordConfiguration();
  struct ConfigRollback {
    PasswordConfiguration value;
    ~ConfigRollback() {
      AppSettings s = QtPassSettings::load();
      s.passwordConfiguration = value;
      QtPassSettings::save(s);
    }
  } rollback{original};

  PasswordConfiguration config = original;
  config.selected = PasswordConfiguration::CUSTOM;
  config.Characters[PasswordConfiguration::CUSTOM] = QString();
  AppSettings toSave = QtPassSettings::load();
  toSave.passwordConfiguration = config;
  QtPassSettings::save(toSave);
  AppSettings s = QtPassSettings::load();
  pass.init(s);

  const QProcessEnvironment env = pass.environment();
  QVERIFY2(
      env.contains(QStringLiteral("PASSWORD_STORE_CHARACTER_SET")),
      "PASSWORD_STORE_CHARACTER_SET should be set even when CUSTOM is empty");
  QVERIFY2(!env.value(QStringLiteral("PASSWORD_STORE_CHARACTER_SET")).isEmpty(),
           "charset should fall back to ALLCHARS, not be empty");
}

void tst_util::updateEnvWslenvContainsRequiredVars() {
  TestPass pass;
  AppSettings s = QtPassSettings::load();
  pass.init(s);
  const QProcessEnvironment env = pass.environment();
  QVERIFY2(env.contains(QStringLiteral("WSLENV")),
           "At least one WSLENV entry expected after Pass construction");
  // Verify Pass::Pass() merged all required keys with correct WSL flags.
  const QString wslenv = env.value(QStringLiteral("WSLENV"));
  QVERIFY2(wslenv.contains(QStringLiteral("PASSWORD_STORE_DIR/p")),
           "WSLENV should include PASSWORD_STORE_DIR/p");
  // /u: forwarded from Windows into WSL, where pass runs. /w is the other
  // direction and would leave pass without the value.
  for (const char *var :
       {"PASSWORD_STORE_SIGNING_KEY", "PASSWORD_STORE_GENERATED_LENGTH",
        "PASSWORD_STORE_CHARACTER_SET", "PASSWORD_STORE_GPG_OPTS"}) {
    const QString entry = QString::fromLatin1(var) + QStringLiteral("/u");
    QVERIFY2(wslenv.split(u':').contains(entry),
             qPrintable(QStringLiteral("WSLENV should include ") + entry));
  }
  // The bare-repository guard reaches git under WSL: the count and every
  // numbered entry below it.
  const int gitConfigCount =
      env.value(QStringLiteral("GIT_CONFIG_COUNT")).toInt();
  QVERIFY(gitConfigCount > 0);
  QVERIFY(wslenv.split(u':').contains(QStringLiteral("GIT_CONFIG_COUNT/u")));
  for (int i = 0; i < gitConfigCount; ++i) {
    for (const QString &entry :
         {QStringLiteral("GIT_CONFIG_KEY_%1/u").arg(i),
          QStringLiteral("GIT_CONFIG_VALUE_%1/u").arg(i)}) {
      QVERIFY2(wslenv.split(u':').contains(entry),
               qPrintable(QStringLiteral("WSLENV should include ") + entry));
    }
  }
  // Only QtPass's own entries: a user's inherited MY_VAR/w is valid.
  for (const QString &entry : wslenv.split(u':')) {
    QVERIFY2(!(entry.startsWith(QLatin1String("PASSWORD_STORE_")) &&
               entry.endsWith(QLatin1String("/w"))),
             qPrintable(entry +
                        QStringLiteral(" would be forwarded out of WSL only")));
  }
}

/**
 * @brief The pass backend gets the decryption output limit through
 * PASSWORD_STORE_GPG_OPTS, after the user's own options, once.
 */
void tst_util::gpgOptsCarryTheOutputLimitAfterTheUsersOwn() {
  const bool had = qEnvironmentVariableIsSet("PASSWORD_STORE_GPG_OPTS");
  const QByteArray previous = qgetenv("PASSWORD_STORE_GPG_OPTS");
  const auto restore = qScopeGuard([had, previous] {
    if (had) {
      qputenv("PASSWORD_STORE_GPG_OPTS", previous);
    } else {
      qunsetenv("PASSWORD_STORE_GPG_OPTS");
    }
  });
  // pass's shell splits on tabs and newlines too.
  qputenv("PASSWORD_STORE_GPG_OPTS", "--trust-model\talways\n");
  TestPass pass;
  AppSettings s = QtPassSettings::load();
  pass.init(s);
  pass.updateEnv();
  pass.updateEnv();
  const QString expected = QStringLiteral("--trust-model always ") +
                           Pass::maxOutputArgs().join(QLatin1Char(' '));
  QCOMPARE(pass.environment().value(QStringLiteral("PASSWORD_STORE_GPG_OPTS")),
           expected);
}

void tst_util::passUmaskReadsOctalOrFallsBackTo077() {
  QCOMPARE(Util::passUmask(QString()), 077);
  QCOMPARE(Util::passUmask(QStringLiteral("027")), 027);
  QCOMPARE(Util::passUmask(QStringLiteral("0077")), 077);
  QCOMPARE(Util::passUmask(QStringLiteral("022")), 022);
  for (const QString &bad :
       {QStringLiteral("8"), QStringLiteral("abc"), QStringLiteral("07777"),
        QStringLiteral("-1"), QStringLiteral(" 0022 "),
        QStringLiteral("022\n")}) {
    QCOMPARE(Util::passUmask(bad), 077);
  }
}

/**
 * @brief As pass does at its start: an inherited GIT_DIR (and the rest)
 * cannot send QtPass's commits elsewhere, and what git and gpg create is
 * the user's alone. The umask is the children's, not QtPass's own: a
 * browser or file manager QtPass opens keeps the session's.
 */
void tst_util::processDefaultsClearGitRedirectsAndSetTheUmask() {
  struct Saved {
    const char *name;
    bool had;
    QByteArray value;
  };
  QList<Saved> saved;
  for (const char *name : {"GIT_DIR", "GIT_WORK_TREE", "GIT_GLOB_PATHSPECS",
                           "PASSWORD_STORE_UMASK"}) {
    saved.append({name, qEnvironmentVariableIsSet(name), qgetenv(name)});
  }
  qputenv("GIT_DIR", "/nonexistent/elsewhere.git");
  qputenv("GIT_WORK_TREE", "/nonexistent");
  qputenv("GIT_GLOB_PATHSPECS", "1"); // git refuses it with literal ones
  qputenv("PASSWORD_STORE_UMASK", "027");
#ifdef Q_OS_UNIX
  const mode_t before = ::umask(022);
#endif
  Util::applyPassProcessDefaults();
  QVERIFY(!qEnvironmentVariableIsSet("GIT_DIR"));
  QVERIFY(!qEnvironmentVariableIsSet("GIT_WORK_TREE"));
  QVERIFY(!qEnvironmentVariableIsSet("GIT_GLOB_PATHSPECS"));
#ifdef Q_OS_UNIX
  const mode_t own = ::umask(022);
  QString childUmask;
  const int rc = Executor::executeBlocking(
      QStringLiteral("/bin/sh"),
      {QStringLiteral("-c"), QStringLiteral("umask")}, &childUmask);
  Executor::setChildUmask(-1);
  ::umask(before);
#endif
  for (const Saved &v : std::as_const(saved)) {
    if (v.had) {
      qputenv(v.name, v.value);
    } else {
      qunsetenv(v.name);
    }
  }
#ifdef Q_OS_UNIX
  QCOMPARE(static_cast<int>(own), 022);
  QCOMPARE(rc, 0);
  QCOMPARE(childUmask.trimmed().toInt(nullptr, 8), 027);
#endif
}

/**
 * @brief Folders QtPass makes in the store follow the store's umask (077
 * by default: owner-only), also with a session umask of 022, and an
 * existing folder is left as it is.
 */
void tst_util::mkpathForStoreFollowsTheStoreUmask() {
#ifndef Q_OS_UNIX
  QSKIP("folder modes are a Unix permission");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const auto modeOf = [](const QString &path) {
    struct stat st{};
    return ::stat(QFile::encodeName(path).constData(), &st) == 0
               ? static_cast<int>(st.st_mode & 0777)
               : -1;
  };
  const mode_t before = ::umask(022);
  const int previous = Executor::childUmask();
  Executor::setChildUmask(-1);
  const QString deep = dir.filePath(QStringLiteral("a/b/c"));
  const bool made = Util::mkpathForStore(deep);
  Executor::setChildUmask(007); // a store shared with a group
  const bool madeShared =
      Util::mkpathForStore(dir.filePath(QStringLiteral("shared/x")));
  Executor::setChildUmask(previous);
  const QString open = dir.filePath(QStringLiteral("open"));
  QDir().mkdir(open);
  ::umask(before);
  QVERIFY(made && madeShared);
  QCOMPARE(modeOf(dir.filePath(QStringLiteral("a"))), 0700);
  QCOMPARE(modeOf(deep), 0700);
  QCOMPARE(modeOf(dir.filePath(QStringLiteral("shared/x"))), 0770);
  QVERIFY(Util::mkpathForStore(open));
  QCOMPARE(modeOf(open), 0755);
  QFile file(dir.filePath(QStringLiteral("file")));
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.close();
  QVERIFY2(!Util::mkpathForStore(file.fileName()), "a file is no folder");
#endif
}

/**
 * @brief The Git pin is judged when Git runs, not only at updateEnv(): a
 *        store without a .git is pinned to its own (so `git init` can make
 *        it); a .git that appears afterwards and is not the user's is then
 *        refused for a blocking call and for a queued one alike (#2089).
 */
void tst_util::gitPinIsJudgedWhenGitRuns() {
#ifndef Q_OS_UNIX
  QSKIP("the ownership check is Unix-only");
#else
  QTemporaryDir home;
  QVERIFY(home.isValid());
  const QString store = QDir(home.path()).filePath(QStringLiteral("a:b/store"));
  QVERIFY(QDir().mkpath(store));
  const QString real = QFileInfo(store).canonicalFilePath();
  const auto owner = qScopeGuard([] { Util::setGitOwnerForTests({}); });

  TestPass pass;
  AppSettings s = QtPassSettings::load();
  s.passStore = store;
  s.gitUseParentRepository = false;
  pass.init(s);
  // No .git yet: pinned to the one git init would make.
  QCOMPARE(pass.environment().value(QStringLiteral("GIT_DIR")),
           QDir(real).filePath(QStringLiteral(".git")));

  // One appears, and it is someone else's.
  QVERIFY(QDir(real).mkdir(QStringLiteral(".git")));
  Util::setGitOwnerForTests(static_cast<uint>(::geteuid()) + 1);

  // A blocking call starts in the store as it is now.
  QCOMPARE(pass.callStoreEnvironment().value(QStringLiteral("GIT_DIR")),
           QStringLiteral("/dev/null/.git"));

  // So does a queued one: a stand-in git says which GIT_DIR it got.
  const QString log = QDir(home.path()).filePath(QStringLiteral("git-dir.log"));
  const QString git = QDir(home.path()).filePath(QStringLiteral("log-git"));
  {
    QFile f(git);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\nprintf '%s\\n' \"$GIT_DIR\" > '" +
            QFile::encodeName(log) + "'\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  pass.callExecuteWrapper(Enums::GIT_PULL, git, {QStringLiteral("pull")});
  QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(log).size() > 0, 5000);
  QFile got(log);
  QVERIFY(got.open(QIODevice::ReadOnly));
  QCOMPARE(QString::fromUtf8(got.readAll()).trimmed(),
           QStringLiteral("/dev/null/.git"));
  got.close();

  // And the re-encryption worker, whose environment was taken before the
  // .git changed hands: its own Git process is judged when it starts.
  Util::setGitOwnerForTests({});
  QVERIFY(QFile::remove(log));
  pass.setReencryptEnv(pass.callStoreEnvironment());
  QCOMPARE(pass.callStoreEnvironment().value(QStringLiteral("GIT_DIR")),
           QDir(real).filePath(QStringLiteral(".git")));
  Util::setGitOwnerForTests(static_cast<uint>(::geteuid()) + 1);
  QThread *worker = QThread::create([&pass, &git] {
    pass.callExecBlockingOnWorker(git, {QStringLiteral("status")});
  });
  worker->start();
  QVERIFY(worker->wait(10000));
  delete worker;
  QFile fromWorker(log);
  QVERIFY(fromWorker.open(QIODevice::ReadOnly));
  QCOMPARE(QString::fromUtf8(fromWorker.readAll()).trimmed(),
           QStringLiteral("/dev/null/.git"));
#endif
}

/**
 * @brief Another user's store is pinned after all when git's safe.directory
 *        trusts it, as git's own ownership check would: from system, global
 *        or command-line config only, as `*`, the exact path (also through a
 *        link) or a prefix with a trailing slash and `*`; an empty value
 *        forgets what came before, and relative or local entries, a file
 *        named by GIT_CONFIG, or an includeIf on "gitdir:", count for
 *        nothing (#2094).
 */
void tst_util::gitPinHonoursSafeDirectory() {
#ifndef Q_OS_UNIX
  QSKIP("the ownership check is Unix-only");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("git not found");
  }
  QTemporaryDir home;
  QVERIFY(home.isValid());
  const QString store = QDir(home.path()).filePath(QStringLiteral("a:b/store"));
  QVERIFY(QDir().mkpath(store));
  QVERIFY(QProcess::execute(
              git, {QStringLiteral("init"), QStringLiteral("-q"), store}) == 0);
  const QString real = QFileInfo(store).canonicalFilePath();
  const QString parent = QFileInfo(real).absolutePath();
  const QString link = QDir(home.path()).filePath(QStringLiteral("link"));
  QVERIFY(QFile::link(real, link));

  const QString global = QDir(home.path()).filePath(QStringLiteral("global"));
  qputenv("GIT_CONFIG_GLOBAL", QFile::encodeName(global));
  const auto restore = qScopeGuard([] {
    qputenv("GIT_CONFIG_GLOBAL", "/dev/null");
    qunsetenv("GIT_CONFIG_COUNT");
    qunsetenv("GIT_CONFIG_KEY_0");
    qunsetenv("GIT_CONFIG_VALUE_0");
    qunsetenv("GIT_CONFIG");
  });
  const auto trust = [&global](const QStringList &entries) {
    QFile f(global);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return false;
    }
    f.write("[safe]\n");
    for (const QString &entry : entries) {
      f.write("\tdirectory = \"" + entry.toUtf8() + "\"\n");
    }
    return true;
  };
  const uint other = static_cast<uint>(::geteuid()) + 1;
  const auto pinned = [&] {
    for (const auto &[name, value] :
         Util::gitStoreVariables(store, git, other)) {
      if (name == QLatin1String("GIT_DIR")) {
        return value == QDir(real).filePath(QStringLiteral(".git"));
      }
    }
    return false;
  };

  QVERIFY(trust({}));
  QVERIFY(!pinned());
  QVERIFY(trust({real}));
  QVERIFY(pinned());
  QVERIFY(trust({link}));
  QVERIFY(pinned());
  QVERIFY(trust({QStringLiteral("*")}));
  QVERIFY(pinned());
  QVERIFY(trust({parent + QStringLiteral("/*")}));
  QVERIFY(pinned());
  // Below the store, not the store itself.
  QVERIFY(trust({real + QStringLiteral("/*")}));
  QVERIFY(!pinned());
  // Forgotten by an empty entry, and trusted again after it.
  QVERIFY(trust({QStringLiteral("*"), QString()}));
  QVERIFY(!pinned());
  QVERIFY(trust({QStringLiteral("*"), QString(), real}));
  QVERIFY(pinned());
  // Another folder, and one that does not exist.
  QVERIFY(trust({home.path(), QStringLiteral("/nonexistent/*")}));
  QVERIFY(!pinned());
  // Relative entries, even where they would name the store.
  const QString cwd = QDir::currentPath();
  QVERIFY(QDir::setCurrent(parent));
  const auto back = qScopeGuard([&cwd] { QDir::setCurrent(cwd); });
  QVERIFY(trust({QStringLiteral("store"), QStringLiteral("./store")}));
  QVERIFY(!pinned());
  QVERIFY(QDir::setCurrent(real));
  QVERIFY(trust({QStringLiteral(".")}));
  QVERIFY(!pinned());
  QVERIFY(QDir::setCurrent(cwd));

  // The repository cannot vouch for itself, not even with QtPass started
  // inside it.
  QVERIFY(trust({}));
  QVERIFY(QProcess::execute(
              git, {QStringLiteral("-C"), store, QStringLiteral("config"),
                    QStringLiteral("safe.directory"), QStringLiteral("*")}) ==
          0);
  QVERIFY(QDir::setCurrent(real));
  QVERIFY(!pinned());
  QVERIFY(QDir::setCurrent(cwd));

  // GIT_CONFIG is git config's alone: the ownership check does not read
  // it, and it hides neither the global entries nor stands in for them.
  const QString file = QDir(home.path()).filePath(QStringLiteral("file"));
  {
    QFile f(file);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("[safe]\n\tdirectory = *\n");
  }
  qputenv("GIT_CONFIG", QFile::encodeName(file));
  QVERIFY(trust({}));
  QVERIFY(!pinned());
  QVERIFY(trust({real}));
  QVERIFY(pinned());
  qunsetenv("GIT_CONFIG");

  // Includes as git's check takes them: an unconditional one counts; one
  // on "gitdir:" never matches there, whichever folder it names, and
  // another one's presence does not get in the way.
  const auto writeGlobal = [&global](const QByteArray &text) {
    QFile f(global);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(text) == text.size();
  };
  const QByteArray included = QFile::encodeName(file);
  QVERIFY(writeGlobal("[include]\n\tpath = \"" + included + "\"\n"));
  QVERIFY(pinned());
  QVERIFY(writeGlobal("[safe]\n\tdirectory = \"" + QFile::encodeName(real) +
                      "\"\n[includeIf \"gitdir:/elsewhere/\"]\n\tpath = \"" +
                      included + "\"\n"));
  QVERIFY(pinned());
  QVERIFY(writeGlobal("[includeIf \"gitdir:" + QFile::encodeName(real) +
                      "/\"]\n\tpath = \"" + included + "\"\n"));
  QVERIFY(QDir::setCurrent(real));
  QVERIFY(!pinned());
  QVERIFY(QDir::setCurrent(cwd));

  // The command line counts.
  qputenv("GIT_CONFIG_COUNT", "1");
  qputenv("GIT_CONFIG_KEY_0", "safe.directory");
  qputenv("GIT_CONFIG_VALUE_0", QFile::encodeName(real));
  QVERIFY(pinned());

  // A git that never answers trusts nothing, and is not waited for.
  const QString stuck = QDir(home.path()).filePath(QStringLiteral("stuck-git"));
  {
    QFile f(stuck);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nexec sleep 60\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  QElapsedTimer waited;
  waited.start();
  bool stuckPinned = false;
  for (const auto &[name, value] :
       Util::gitStoreVariables(store, stuck, other)) {
    if (name == QLatin1String("GIT_DIR")) {
      stuckPinned = value != QLatin1String("/dev/null/.git");
    }
  }
  QVERIFY(!stuckPinned);
  QVERIFY2(waited.elapsed() < 20000,
           qPrintable(QString::number(waited.elapsed())));
#endif
}

/**
 * @brief git splits GIT_CEILING_DIRECTORIES on ":" (";" on Windows): a store
 *        whose parent path holds one cannot be fenced by the ceiling, so
 *        GIT_DIR and GIT_WORK_TREE name the store's own repository instead
 *        (#2076). Without one git finds none, not the one above; with one
 *        it finds that. An ordinary path keeps the ceiling alone.
 */
/**
 * @brief A HEAD that is a link to a FIFO (or a device) does not block the
 *        repository check: a pushed commit can carry such a link, and the
 *        open waited forever on the GUI thread when Settings opened.
 */
void tst_util::repositoryPassClimbsToNeverBlocksOnHead() {
#ifdef Q_OS_WIN
  QSKIP("pass runs in WSL on Windows; there is no check");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QDir dir(scratch.path());
  QVERIFY(dir.mkpath(QStringLiteral("repo/.git/objects")));
  QVERIFY(dir.mkpath(QStringLiteral("repo/.git/refs")));
  const QString fifo = dir.filePath(QStringLiteral("fifo"));
  QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  QVERIFY(QFile::link(fifo, dir.filePath(QStringLiteral("repo/.git/HEAD"))));
  const QString store = dir.filePath(QStringLiteral("repo/a:b/store"));
  QVERIFY(QDir().mkpath(store));

  QString found = QStringLiteral("not run");
  QScopedPointer<QThread> worker(QThread::create(
      [&found, &store] { found = Util::repositoryPassClimbsTo(store); }));
  worker->start();
  const bool done = worker->wait(5000);
  if (!done) {
    // Let the blocked open go, so the thread ends before the test does.
    const int fd =
        ::open(QFile::encodeName(fifo).constData(), O_WRONLY | O_NONBLOCK);
    if (fd >= 0) {
      ::close(fd);
    }
    worker->wait();
  }
  QVERIFY2(done, "the check blocked on HEAD");
  QVERIFY2(found.isEmpty(), qPrintable(found));

  // git's own links still count, as git judges them: a HEAD that links to
  // "refs/..." (not read), but not one linking anywhere else, whatever the
  // file there holds; and a .git link to a gitfile naming the repository.
  const auto writeFile = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  for (const char *name : {"linked", "elsewhere"}) {
    QVERIFY(dir.mkpath(QLatin1String(name) + QStringLiteral("/.git/objects")));
    QVERIFY(dir.mkpath(QLatin1String(name) + QStringLiteral("/.git/refs")));
  }
  QVERIFY(QFile::link(QStringLiteral("refs/heads/main"),
                      dir.filePath(QStringLiteral("linked/.git/HEAD"))));
  const QString linkedStore = dir.filePath(QStringLiteral("linked/c:d/store"));
  QVERIFY(QDir().mkpath(linkedStore));
  QCOMPARE(
      Util::repositoryPassClimbsTo(linkedStore),
      QFileInfo(dir.filePath(QStringLiteral("linked"))).canonicalFilePath());
  QVERIFY(writeFile(dir.filePath(QStringLiteral("elsewhere/.git/head-file")),
                    "ref: refs/heads/main\n"));
  QVERIFY(QFile::link(QStringLiteral("head-file"),
                      dir.filePath(QStringLiteral("elsewhere/.git/HEAD"))));
  const QString elsewhereStore =
      dir.filePath(QStringLiteral("elsewhere/g:h/store"));
  QVERIFY(QDir().mkpath(elsewhereStore));
  QVERIFY(Util::repositoryPassClimbsTo(elsewhereStore).isEmpty());

  QVERIFY(dir.mkpath(QStringLiteral("gitdir/objects")));
  QVERIFY(dir.mkpath(QStringLiteral("gitdir/refs")));
  QVERIFY(writeFile(dir.filePath(QStringLiteral("gitdir/HEAD")),
                    "ref: refs/heads/main\n"));
  QVERIFY(dir.mkpath(QStringLiteral("worktree")));
  QVERIFY(writeFile(
      dir.filePath(QStringLiteral("gitfile")),
      "gitdir: " + QFile::encodeName(dir.filePath(QStringLiteral("gitdir"))) +
          "\n"));
  QVERIFY(QFile::link(dir.filePath(QStringLiteral("gitfile")),
                      dir.filePath(QStringLiteral("worktree/.git"))));
  const QString gitfileStore =
      dir.filePath(QStringLiteral("worktree/e:f/store"));
  QVERIFY(QDir().mkpath(gitfileStore));
  QCOMPARE(
      Util::repositoryPassClimbsTo(gitfileStore),
      QFileInfo(dir.filePath(QStringLiteral("worktree"))).canonicalFilePath());
#endif
}

/**
 * @brief Util::repositoryPassClimbsTo() names the repository git finds from
 *        the store under pass's own ceiling ("$PREFIX/.."), and nothing
 *        where git finds none or the store's own: a colon above the store
 *        or in its own name, a plain path, a store with its own `.git`, and
 *        a store that does not exist yet.
 */
void tst_util::repositoryPassClimbsToMatchesGit() {
#ifdef Q_OS_WIN
  QSKIP("pass runs in WSL on Windows; there is no check");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("git not found");
  }
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QDir dir(scratch.path());
  const QString home =
      QFileInfo(dir.filePath(QStringLiteral("home"))).absoluteFilePath();
  QVERIFY(dir.mkpath(QStringLiteral("home")));
  const QProcessEnvironment env = [] {
    QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
    e.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    e.insert(QStringLiteral("GIT_CONFIG_GLOBAL"), QStringLiteral("/dev/null"));
    // What pass unsets, so an inherited repository (a Git hook, an IDE)
    // cannot stand in for the temporary ones.
    for (const char *name :
         {"GIT_DIR", "GIT_WORK_TREE", "GIT_NAMESPACE", "GIT_INDEX_FILE",
          "GIT_INDEX_VERSION", "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR",
          "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_CEILING_DIRECTORIES"}) {
      e.remove(QString::fromLatin1(name));
    }
    return e;
  }();
  const auto gitInit = [&git, &env](const QString &where) {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(git, {QStringLiteral("init"), QStringLiteral("-q"), where});
    return p.waitForFinished(10000) && p.exitCode() == 0;
  };
  QVERIFY(gitInit(home));
  const QString real = QFileInfo(home).canonicalFilePath();

  // What pass's git would use, run as pass runs it.
  const auto passGit = [&git, &env](const QString &store) {
    QProcessEnvironment withCeiling = env;
    withCeiling.insert(QStringLiteral("GIT_CEILING_DIRECTORIES"),
                       store + QStringLiteral("/.."));
    QProcess p;
    p.setProcessEnvironment(withCeiling);
    p.start(git, {QStringLiteral("-C"), store, QStringLiteral("rev-parse"),
                  QStringLiteral("--show-toplevel")});
    p.waitForFinished(10000);
    return p.exitCode() == 0
               ? QString::fromUtf8(p.readAllStandardOutput()).trimmed()
               : QString();
  };

  for (const QString &name :
       {QStringLiteral("a:b/store"), QStringLiteral("x/pass:store")}) {
    const QString store = QDir(home).filePath(name);
    QVERIFY(QDir().mkpath(store));
    QCOMPARE(passGit(store), real);
    QCOMPARE(Util::repositoryPassClimbsTo(store), real);
  }

  // The first piece of "home/:vault/.." is "home/", a ceiling git keeps.
  // By string: QDir takes ":vault" for a resource path.
  const QString vault = home + QStringLiteral("/:vault");
  QVERIFY(QDir().mkpath(vault));
  QVERIFY(passGit(vault).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(vault).isEmpty());
  // Not created yet, its nearest folder is that ceiling itself: once pass
  // creates it, git stops there too.
  const QString newVault = home + QStringLiteral("/:new");
  QVERIFY(Util::repositoryPassClimbsTo(newVault).isEmpty());
  QVERIFY(QDir().mkpath(newVault));
  QVERIFY(passGit(newVault).isEmpty());
  // After "::" git keeps a piece as written: "<home>/x/.." is no ceiling
  // then, although it resolves to the folder holding the repository.
  QVERIFY(QDir(home).mkpath(QStringLiteral("x")));
  const QString afterEmpty =
      home + QStringLiteral("/q::") + home + QStringLiteral("/x");
  QVERIFY(QDir().mkpath(afterEmpty));
  QCOMPARE(passGit(afterEmpty), real);
  QCOMPARE(Util::repositoryPassClimbsTo(afterEmpty), real);
  // Folders named ":" and ":x": the pieces are "home/" and "/", and the
  // longer one stops git.
  const QString twoCeilings = home + QStringLiteral("/:/:x");
  QVERIFY(QDir().mkpath(twoCeilings));
  QVERIFY(passGit(twoCeilings).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(twoCeilings).isEmpty());
  // A piece naming a folder that is not above the store is no ceiling for
  // it, however long.
  const QString elsewhere = dir.filePath(QStringLiteral("elsewhere"));
  QVERIFY(QDir().mkpath(elsewhere));
  const QString notAbove =
      home + QStringLiteral("/:") + elsewhere + QStringLiteral("/:y");
  QVERIFY(QDir().mkpath(notAbove));
  QVERIFY(passGit(notAbove).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(notAbove).isEmpty());
  {
    // Relative pieces are no ceiling, wherever QtPass runs from; a relative
    // store is under the working folder, also one named ":w".
    const QString cwd = QDir::currentPath();
    const auto back = qScopeGuard([&cwd] { QDir::setCurrent(cwd); });
    QVERIFY(QDir(home).mkpath(QStringLiteral("sub/q:.")));
    QVERIFY(QDir::setCurrent(QDir(home).filePath(QStringLiteral("sub"))));
    const QString relativePiece = home + QStringLiteral("/sub/q:.");
    QCOMPARE(passGit(relativePiece), real);
    QCOMPARE(Util::repositoryPassClimbsTo(relativePiece), real);
    QVERIFY(QDir::setCurrent(home));
    QVERIFY(QDir().mkpath(home + QStringLiteral("/:w")));
    QCOMPARE(passGit(QStringLiteral(":w")), real);
    QCOMPARE(Util::repositoryPassClimbsTo(QStringLiteral(":w")), real);
  }

  const QString plain = QDir(home).filePath(QStringLiteral("plain/store"));
  QVERIFY(QDir().mkpath(plain));
  QVERIFY(passGit(plain).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(plain).isEmpty());
  // Not there yet, but pass creates it and then has its ceiling.
  QVERIFY(Util::repositoryPassClimbsTo(
              QDir(home).filePath(QStringLiteral("plain/new/store")))
              .isEmpty());

  const QString own = QDir(home).filePath(QStringLiteral("c:d/own"));
  QVERIFY(QDir().mkpath(own));
  QVERIFY(gitInit(own));
  QCOMPARE(passGit(own), QFileInfo(own).canonicalFilePath());
  QVERIFY2(Util::repositoryPassClimbsTo(own).isEmpty(),
           "the store's own repository is found first");

  // An empty .git is no repository: git passes it by.
  const QString emptyDotGit = QDir(home).filePath(QStringLiteral("e:g/store"));
  QVERIFY(QDir(emptyDotGit).mkpath(QStringLiteral(".git")));
  QCOMPARE(passGit(emptyDotGit), real);
  QCOMPARE(Util::repositoryPassClimbsTo(emptyDotGit), real);
  // Nor is a .git folder missing objects/, or with a HEAD naming nothing.
  const auto halfRepository = [&](const QString &name, bool objects,
                                  const QByteArray &head) {
    const QString store = QDir(home).filePath(name);
    const QDir dotGit(QDir(store).filePath(QStringLiteral(".git")));
    if (!dotGit.mkpath(QStringLiteral("refs")) ||
        (objects && !dotGit.mkpath(QStringLiteral("objects")))) {
      return false;
    }
    QFile file(dotGit.filePath(QStringLiteral("HEAD")));
    if (!file.open(QIODevice::WriteOnly)) {
      return false;
    }
    file.write(head);
    file.close();
    return passGit(store) == real &&
           Util::repositoryPassClimbsTo(store) == real;
  };
  QVERIFY(halfRepository(QStringLiteral("m:o/store"), false,
                         "ref: refs/heads/main\n"));
  QVERIFY(halfRepository(QStringLiteral("m:p/store"), true, "garbage\n"));
  // A .git file naming a repository elsewhere is the store's own, a
  // relative one as well; one naming nothing is passed by.
  const QString linkedRepo = dir.filePath(QStringLiteral("linked-repo"));
  QVERIFY(gitInit(linkedRepo));
  for (const QString &gitdir :
       {QFileInfo(linkedRepo).canonicalFilePath() + QStringLiteral("/.git"),
        QStringLiteral("../../../linked-repo/.git")}) {
    const QString withFile = QDir(home).filePath(QStringLiteral("f:h/store"));
    QVERIFY(QDir().mkpath(withFile));
    QFile dotGit(QDir(withFile).filePath(QStringLiteral(".git")));
    QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
    dotGit.write("gitdir: " + gitdir.toUtf8() + "\n");
    dotGit.close();
    QCOMPARE(passGit(withFile), QFileInfo(withFile).canonicalFilePath());
    QVERIFY2(Util::repositoryPassClimbsTo(withFile).isEmpty(),
             qPrintable(gitdir));
  }
  // A relative .git file above the store is read from its own folder: pass
  // commits to the work tree there.
  const QString aboveFile = QDir(home).filePath(QStringLiteral("rel:x"));
  QVERIFY(QDir(aboveFile).mkpath(QStringLiteral("store")));
  {
    QFile dotGit(QDir(aboveFile).filePath(QStringLiteral(".git")));
    QVERIFY(dotGit.open(QIODevice::WriteOnly));
    dotGit.write("gitdir: ../../linked-repo/.git\n");
  }
  const QString underFile = QDir(aboveFile).filePath(QStringLiteral("store"));
  const QString aboveReal = QFileInfo(aboveFile).canonicalFilePath();
  QCOMPARE(passGit(underFile), aboveReal);
  QCOMPARE(Util::repositoryPassClimbsTo(underFile), aboveReal);
  // Any other .git file stops git with an error: pass commits nothing.
  for (const QByteArray &content : {QByteArray("gitdir: nowhere\n"),
                                    QByteArray("garbage\n"), QByteArray()}) {
    const QString brokenFile = QDir(home).filePath(QStringLiteral("i:k/store"));
    QVERIFY(QDir().mkpath(brokenFile));
    QFile dotGit(QDir(brokenFile).filePath(QStringLiteral(".git")));
    QVERIFY(dotGit.open(QIODevice::WriteOnly | QIODevice::Truncate));
    dotGit.write(content);
    dotGit.close();
    QVERIFY(passGit(brokenFile).isEmpty());
    QVERIFY2(Util::repositoryPassClimbsTo(brokenFile).isEmpty(),
             content.constData());
  }
  // Inside a bare repository git stops, and pass finds no work tree.
  const QString bare = QDir(home).filePath(QStringLiteral("bare:r"));
  {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(git, {QStringLiteral("init"), QStringLiteral("-q"),
                  QStringLiteral("--bare"), bare});
    QVERIFY(p.waitForFinished(10000) && p.exitCode() == 0);
  }
  const QString inBare = QDir(bare).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(inBare));
  QVERIFY(passGit(inBare).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(inBare).isEmpty());

  // Not created yet: the folders above it still count, by their real path
  // also when the store is spelled through a link (on macOS the temporary
  // folder is under /var, a link to /private/var).
  QCOMPARE(Util::repositoryPassClimbsTo(
               QDir(home).filePath(QStringLiteral("e:f/missing/store"))),
           real);
  const QString linked = dir.filePath(QStringLiteral("linked"));
  QVERIFY(QFile::link(home, linked));
  QCOMPARE(Util::repositoryPassClimbsTo(
               QDir(linked).filePath(QStringLiteral("i:j/missing/store"))),
           real);

  // "link/.." is the parent of the link's target, as the kernel and git
  // resolve it, not the folder the link is in.
  QVERIFY(QDir(home).mkpath(QStringLiteral("sub")));
  QVERIFY(QDir(home).mkpath(QStringLiteral("k:l/store")));
  const QString toSub = dir.filePath(QStringLiteral("to-sub"));
  QVERIFY(QFile::link(QDir(home).filePath(QStringLiteral("sub")), toSub));
  const QString throughLink = toSub + QStringLiteral("/../k:l/store");
  QCOMPARE(passGit(throughLink), real);
  QCOMPARE(Util::repositoryPassClimbsTo(throughLink), real);
  QCOMPARE(Util::repositoryPassClimbsTo(
               toSub + QStringLiteral("/../m:n/missing/store")),
           real);

  // Nothing above at all.
  const QString lone = dir.filePath(QStringLiteral("g:h/store"));
  QVERIFY(QDir().mkpath(lone));
  QVERIFY(passGit(lone).isEmpty());
  QVERIFY(Util::repositoryPassClimbsTo(lone).isEmpty());
#endif
}

void tst_util::gitStaysInTheStoreWhenItsParentHoldsTheSeparator() {
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("git not found");
  }
  QTemporaryDir home;
  QVERIFY(home.isValid());
  QVERIFY(QProcess::execute(git, {QStringLiteral("init"), QStringLiteral("-q"),
                                  home.path()}) == 0);
  // git's list separator: ";" on Windows (where ":" is no file name), ":"
  // elsewhere.
#ifdef Q_OS_WIN
  const QString store = QDir(home.path()).filePath(QStringLiteral("a;b/store"));
#else
  const QString store = QDir(home.path()).filePath(QStringLiteral("a:b/store"));
#endif
  QVERIFY(QDir().mkpath(store));
  const QString real = QFileInfo(store).canonicalFilePath();
  const auto gitDir = [&git](const QString &dir,
                             const QProcessEnvironment &env) {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(git, {QStringLiteral("-C"), dir, QStringLiteral("rev-parse"),
                  QStringLiteral("--absolute-git-dir")});
    p.waitForFinished(10000);
    return p.exitCode() == 0
               ? QString::fromUtf8(p.readAllStandardOutput()).trimmed()
               : QString();
  };

  // The helper: the ceiling, and the store's own repository named.
  const auto vars = Util::gitStoreVariables(store);
  QHash<QString, QString> named;
  for (const auto &[name, value] : vars) {
    named.insert(name, value);
  }
  QCOMPARE(named.value(QStringLiteral("GIT_CEILING_DIRECTORIES")),
           QFileInfo(real).absolutePath());
  QCOMPARE(named.value(QStringLiteral("GIT_DIR")),
           QDir(real).filePath(QStringLiteral(".git")));
  QCOMPARE(named.value(QStringLiteral("GIT_WORK_TREE")), real);
  // An ordinary path: the ceiling alone.
  QCOMPARE(Util::gitStoreVariables(home.path()).size(), 1);

  // As the backend sets it: git does not reach the repository above.
  TestPass pass;
  AppSettings s = QtPassSettings::load();
  s.passStore = store;
  s.gitUseParentRepository = false;
  pass.init(s);
  const QProcessEnvironment env = pass.environment();
  QCOMPARE(env.value(QStringLiteral("GIT_DIR")),
           QDir(real).filePath(QStringLiteral(".git")));
  QVERIFY2(gitDir(store, env).isEmpty(),
           qPrintable("git found " + gitDir(store, env)));
  // The store's own repository, once there, is the one.
  QVERIFY(QProcess::execute(
              git, {QStringLiteral("init"), QStringLiteral("-q"), store}) == 0);
  QCOMPARE(gitDir(store, env), QDir(real).filePath(QStringLiteral(".git")));

  // Kept inside a larger repository on purpose: nothing is pinned.
  s.gitUseParentRepository = true;
  pass.init(s);
  QVERIFY(!pass.environment().contains(QStringLiteral("GIT_DIR")));
  QVERIFY(!pass.environment().contains(QStringLiteral("GIT_WORK_TREE")));

#ifdef Q_OS_UNIX
  // Another user's store: an explicit GIT_DIR would skip git's ownership
  // check, so nothing is pinned to it; git finds no repository at all,
  // neither the store's nor the one above.
  QHash<QString, QString> foreign;
  for (const auto &[name, value] :
       Util::gitStoreVariables(store, {}, static_cast<uint>(::geteuid()) + 1)) {
    foreign.insert(name, value);
  }
  QCOMPARE(foreign.value(QStringLiteral("GIT_DIR")),
           QStringLiteral("/dev/null/.git"));
  QProcessEnvironment foreignEnv = QProcessEnvironment::systemEnvironment();
  for (auto it = foreign.cbegin(); it != foreign.cend(); ++it) {
    foreignEnv.insert(it.key(), it.value());
  }
  QVERIFY2(gitDir(store, foreignEnv).isEmpty(),
           qPrintable("git found " + gitDir(store, foreignEnv)));
#endif
}

/**
 * @brief A store that is not a repository itself but lies inside one (a
 * dotfiles repository in the home folder, say) is not taken for part of it:
 * GIT_CEILING_DIRECTORIES stops git at the store's parent in the
 * environment QtPass runs git in, and only there: QtPass's own, which a file
 * manager or terminal it opens inherits, is left alone.
 */
void tst_util::gitDoesNotClimbAboveTheStore() {
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("git not found");
  }
  QTemporaryDir home;
  QVERIFY(home.isValid());
  QVERIFY(QProcess::execute(git, {QStringLiteral("init"), QStringLiteral("-q"),
                                  home.path()}) == 0);
  const QString store = QDir(home.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  const auto insideARepo = [&git](const QString &dir,
                                  const QProcessEnvironment &env) {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(git, {QStringLiteral("-C"), dir, QStringLiteral("rev-parse"),
                  QStringLiteral("--git-dir")});
    p.waitForFinished(10000);
    return p.exitCode() == 0;
  };

  const QByteArray previous = qgetenv("GIT_CEILING_DIRECTORIES");
  const bool had = qEnvironmentVariableIsSet("GIT_CEILING_DIRECTORIES");
  qunsetenv("GIT_CEILING_DIRECTORIES");
  QVERIFY2(insideARepo(store, QProcessEnvironment::systemEnvironment()),
           "control: git finds the parent repository");

  TestPass pass;
  AppSettings s = QtPassSettings::load();
  s.passStore = store;
  pass.init(s);
  const QString ceiling = QFileInfo(home.path()).canonicalFilePath();
  QCOMPARE(pass.environment().value(QStringLiteral("GIT_CEILING_DIRECTORIES")),
           ceiling);
  const bool stillInside = insideARepo(store, pass.environment());
  const bool leaked = qEnvironmentVariableIsSet("GIT_CEILING_DIRECTORIES");

  // Kept inside a larger repository on purpose: the setting lets git climb
  // again, under whatever ceiling QtPass was started with.
  s.gitUseParentRepository = true;
  pass.init(s);
  QVERIFY(
      !pass.environment().contains(QStringLiteral("GIT_CEILING_DIRECTORIES")));
  const bool optedInFindsParent = insideARepo(store, pass.environment());
  qputenv("GIT_CEILING_DIRECTORIES", "/started/with");
  const QString inherited =
      pass.environment().value(QStringLiteral("GIT_CEILING_DIRECTORIES"));
  qunsetenv("GIT_CEILING_DIRECTORIES");
  s.gitUseParentRepository = false;

  // The configured root a link to a store inside a repository elsewhere:
  // git climbs from the real path, so the ceiling is the real parent.
  QTemporaryDir links;
  QVERIFY(links.isValid());
  const QString link = QDir(links.path()).filePath(QStringLiteral("store"));
  bool viaLinkInside = false;
  // Unix only: on Windows QFile::link() makes a shortcut, a plain file to
  // git and to the file system.
#ifndef Q_OS_WIN
  if (QFile::link(store, link)) {
    s.passStore = link;
    pass.init(s);
    QCOMPARE(
        pass.environment().value(QStringLiteral("GIT_CEILING_DIRECTORIES")),
        ceiling);
    viaLinkInside = insideARepo(link, pass.environment());
  }
#endif

  // No store: no ceiling of a previous one stays behind.
  s.passStore.clear();
  pass.init(s);
  const bool staleCeiling =
      pass.environment().contains(QStringLiteral("GIT_CEILING_DIRECTORIES"));

  if (had) {
    qputenv("GIT_CEILING_DIRECTORIES", previous);
  } else {
    qunsetenv("GIT_CEILING_DIRECTORIES");
  }
  QVERIFY2(!stillInside, "git must not take the parent's repository");
  QVERIFY2(!leaked, "QtPass's own environment must not carry the ceiling");
  QVERIFY2(!viaLinkInside, "nor through a linked store root");
  QVERIFY2(optedInFindsParent,
           "with gitUseParentRepository the parent's repository is used");
  QCOMPARE(inherited, QStringLiteral("/started/with"));
  QVERIFY2(!staleCeiling, "an empty store leaves no ceiling behind");
}

void tst_util::readRegularFileIsBoundedAndRegular() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString path = dir.filePath(QStringLiteral("list"));
  {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("0123456789");
  }
  QCOMPARE(Util::readRegularFile(path, 10).value_or("none"),
           QByteArray("0123456789"));
  QVERIFY2(!Util::readRegularFile(path, 9), "one byte too many");
  QVERIFY(!Util::readRegularFile(dir.filePath(QStringLiteral("missing")), 10));
  QVERIFY2(!Util::readRegularFile(dir.path(), 10), "a folder is no file");
  const QString link = dir.filePath(QStringLiteral("link"));
  if (QFile::link(path, link)) {
    QVERIFY2(!Util::readRegularFile(link, 10), "a link is not followed");
  }
}

/**
 * @brief An entry named with glob characters names itself only: QtPass's
 * `git rm -f -- a[bc].gpg` must not remove ab.gpg and ac.gpg as well.
 * Brackets, not "*", so it runs on Windows too.
 */
void tst_util::gitTakesStorePathsLiterally() {
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("git not found");
  }
  TestPass pass;
  AppSettings s = QtPassSettings::load();
  pass.init(s);
  const QProcessEnvironment env = pass.environment();
  QCOMPARE(env.value(QStringLiteral("GIT_LITERAL_PATHSPECS")),
           QStringLiteral("1"));

  QTemporaryDir store;
  QVERIFY(store.isValid());
  const auto run = [&](const QStringList &args) {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(git,
            QStringList{
                QStringLiteral("-C"), store.path(), QStringLiteral("-c"),
                QStringLiteral("user.name=t"), QStringLiteral("-c"),
                QStringLiteral("user.email=t@example.org"),
                QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")} +
                args);
    p.waitForFinished(10000);
    return p.exitCode();
  };
  QCOMPARE(run({QStringLiteral("init"), QStringLiteral("-q")}), 0);
  for (const char *name : {"a[bc].gpg", "ab.gpg", "ac.gpg"}) {
    QFile f(QDir(store.path()).filePath(QString::fromLatin1(name)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QCOMPARE(run({QStringLiteral("add"), QStringLiteral("-A")}), 0);
  QCOMPARE(run({QStringLiteral("commit"), QStringLiteral("-qm"),
                QStringLiteral("init")}),
           0);
  QCOMPARE(run({QStringLiteral("rm"), QStringLiteral("-qf"),
                QStringLiteral("--"), QStringLiteral("a[bc].gpg")}),
           0);
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("a[bc].gpg"))));
  QVERIFY2(QFileInfo::exists(store.filePath(QStringLiteral("ab.gpg"))) &&
               QFileInfo::exists(store.filePath(QStringLiteral("ac.gpg"))),
           "only the entry named a[bc].gpg goes");
}

// --- gpgErrorMessage tests ---

void tst_util::gpgErrorMessageKeyExpiredStatusToken() {
  QString err = "[GNUPG:] KEYEXPIRED 1234567890\n"
                "gpg: key DEADBEEF: key has expired\n"
                "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise KEYEXPIRED status token");
  QVERIFY2(msg.contains("expired", Qt::CaseInsensitive),
           qPrintable("Expected 'expired' in: " + msg));
}

void tst_util::gpgErrorMessageKeyRevokedStatusToken() {
  QString err = "[GNUPG:] KEYREVOKED\n"
                "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise KEYREVOKED status token");
  QVERIFY2(msg.contains("revoked", Qt::CaseInsensitive),
           qPrintable("Expected 'revoked' in: " + msg));
}

void tst_util::gpgErrorMessageNoPubkeyStatusToken() {
  QString err = "[GNUPG:] NO_PUBKEY DEADBEEFDEADBEEF\n"
                "gpg: DEADBEEF: skipped: No public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise NO_PUBKEY status token");
  QVERIFY2(msg.contains("not found", Qt::CaseInsensitive) ||
               msg.contains("invalid", Qt::CaseInsensitive),
           qPrintable("Expected 'not found' or 'invalid' in: " + msg));
}

void tst_util::gpgErrorMessageInvRecpStatusToken() {
  // reason code 5 = expired
  QString errExpired = "[GNUPG:] INV_RECP 5 DEADBEEF\n"
                       "gpg: [stdin]: encryption failed: Unusable public key";
  QString msgExpired = gpgErrorMessage(errExpired);
  QVERIFY2(!msgExpired.isEmpty(), "Should recognise INV_RECP 5 (expired)");
  QVERIFY2(msgExpired.contains("expired", Qt::CaseInsensitive),
           qPrintable("Expected 'expired' for INV_RECP 5: " + msgExpired));

  // reason code 4 = revoked
  QString errRevoked = "[GNUPG:] INV_RECP 4 DEADBEEF\n"
                       "gpg: [stdin]: encryption failed: Unusable public key";
  QString msgRevoked = gpgErrorMessage(errRevoked);
  QVERIFY2(!msgRevoked.isEmpty(), "Should recognise INV_RECP 4 (revoked)");
  QVERIFY2(msgRevoked.contains("revoked", Qt::CaseInsensitive),
           qPrintable("Expected 'revoked' for INV_RECP 4: " + msgRevoked));

  // generic reason code
  QString errGeneric = "[GNUPG:] INV_RECP 10 DEADBEEF\n"
                       "gpg: [stdin]: encryption failed: Unusable public key";
  QString msgGeneric = gpgErrorMessage(errGeneric);
  QVERIFY2(!msgGeneric.isEmpty(), "Should recognise INV_RECP status token");
  QVERIFY2(msgGeneric.contains("not found", Qt::CaseInsensitive) ||
               msgGeneric.contains("invalid", Qt::CaseInsensitive),
           qPrintable("Expected 'not found' or 'invalid' in: " + msgGeneric));
}

void tst_util::gpgErrorMessageFailureStatusToken() {
  QString err = "[GNUPG:] FAILURE encrypt 67108949";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise FAILURE status token");
  QVERIFY2(msg.contains("failed", Qt::CaseInsensitive),
           qPrintable("Expected 'failed' in: " + msg));
}

void tst_util::gpgErrorMessageKeyExpiredFallback() {
  QString err = "gpg: key DEADBEEF: key has expired\n"
                "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise 'key has expired' fallback");
  QVERIFY2(msg.contains("expired", Qt::CaseInsensitive),
           qPrintable("Expected 'expired' in: " + msg));
}

void tst_util::gpgErrorMessageRevokedFallback() {
  QString err = "gpg: key DEADBEEF: key has been revoked\n"
                "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise 'key has been revoked' fallback");
  QVERIFY2(msg.contains("revoked", Qt::CaseInsensitive),
           qPrintable("Expected 'revoked' in: " + msg));
}

void tst_util::gpgErrorMessageNoPubkeyFallback() {
  QString err = "gpg: DEADBEEF: skipped: No public key\n"
                "gpg: [stdin]: encryption failed: No public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(), "Should recognise 'No public key' fallback");
  QVERIFY2(msg.contains("not found", Qt::CaseInsensitive) ||
               msg.contains("invalid", Qt::CaseInsensitive),
           qPrintable("Expected 'not found' or 'invalid' in: " + msg));
}

/**
 * @brief "Unusable public key" (what gpg says through pass, with no status
 *        tokens) names a key that is there but cannot encrypt: expired,
 *        revoked or without an encryption subkey. It must not be reported as
 *        missing, which sent the user to import a key they already have.
 */
void tst_util::gpgErrorMessageUnusableKeyFallback() {
  const QString err =
      "gpg: 9D94A136B940F90116298B5EDC0BAE19A658F08C: skipped: Unusable "
      "public key\n"
      "gpg: [stdin]: encryption failed: Unusable public key\n"
      "Password encryption aborted.";
  const QString msg = gpgErrorMessage(err);
  QVERIFY2(msg.contains("expired", Qt::CaseInsensitive) &&
               msg.contains("revoked", Qt::CaseInsensitive),
           qPrintable("Expected expired/revoked in: " + msg));
  QVERIFY2(!msg.contains("not found", Qt::CaseInsensitive),
           qPrintable("An unusable key is not a missing one: " + msg));

  // The same words follow an untrusted key; the message must not claim it
  // expired or tell the user to replace a key that only needs trust.
  const QString untrusted =
      "gpg: 1234ABCD: There is no assurance this key belongs to the named "
      "user\n"
      "gpg: [stdin]: encryption failed: Unusable public key";
  const QString trustMsg = gpgErrorMessage(untrusted);
  QVERIFY2(trustMsg.contains("trusted", Qt::CaseInsensitive),
           qPrintable("Expected the trust case to be named: " + trustMsg));
  QVERIFY2(
      !trustMsg.contains("Renew", Qt::CaseInsensitive),
      qPrintable("No renew/replace advice for a trust problem: " + trustMsg));
}

void tst_util::gpgErrorMessageEncryptionFailedFallback() {
  QString err = "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(!msg.isEmpty(),
           "Should recognise generic 'encryption failed' fallback");
  QVERIFY2(msg.contains("failed", Qt::CaseInsensitive),
           qPrintable("Expected 'failed' in: " + msg));
}

void tst_util::gpgErrorMessageUnknownReturnsEmpty() {
  QString err = "some unrelated process error output";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(msg.isEmpty(),
           "Should return empty string for unrecognised GPG output");
}

void tst_util::gpgErrorMessageStatusTokenTakesPriorityOverFallback() {
  // KEYEXPIRED token present alongside a generic "encryption failed" line —
  // the specific expired message should be returned, not the generic fallback.
  QString err = "[GNUPG:] KEYEXPIRED 1234567890\n"
                "gpg: [stdin]: encryption failed: Unusable public key";
  QString msg = gpgErrorMessage(err);
  QVERIFY2(msg.contains("expired", Qt::CaseInsensitive),
           "KEYEXPIRED token should take priority and mention 'expired'");
}

// --- ImitatePass helper / Grep tests ---

void tst_util::grepMatchFileFailedDecryptReturnsEmpty() {
  // grepMatchFile with a non-existent file: executeBlocking fails (rc != 0)
  // so the result must be empty regardless of the regex
  QRegularExpression rx(QStringLiteral(".*"));
  const QProcessEnvironment env;
  const QStringList matches =
      NativeGrep::matchFile(env, QStringLiteral("/nonexistent/gpg"),
                            QStringLiteral("/no/such.gpg"), rx);
  QVERIFY(matches.isEmpty());
}

/**
 * @brief An entry the search listed as a regular file and that a pull then
 *        turned into a link (or put under a linked folder) is not decrypted
 *        through it: each entry is read without following a link and handed
 *        to gpg on stdin. Here the stand-in gpg swaps the other entry for a
 *        link to a file outside the store while it "decrypts" the first.
 *        Scan ANT-2026-5W0UHRED.
 */
void tst_util::grepDoesNotFollowALinkPulledInMidSearch() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in and symlinks");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(write(tmp.filePath(QStringLiteral("outside.txt")),
                "outside secret hit\n"));
  QVERIFY(write(QDir(store).filePath(QStringLiteral("a.gpg")), "A hit\n"));
  QVERIFY(write(QDir(store).filePath(QStringLiteral("b.gpg")), "B hit\n"));
  // "Decrypts" what it is given, the file named last or stdin, and while
  // doing so replaces the other entry by a link to outside.txt.
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  QVERIFY(write(gpg,
                "#!/bin/sh\n"
                "d=$(dirname \"$0\")\n"
                "for a in \"$@\"; do last=\"$a\"; done\n"
                "if [ -f \"$last\" ]; then in=$(cat \"$last\"); "
                "else in=$(cat); fi\n"
                "case \"$in\" in\n"
                "'A hit') other=b ;;\n"
                "'B hit') other=a ;;\n"
                "*) other= ;;\n"
                "esac\n"
                "if [ -n \"$other\" ] && [ ! -L \"$d/store/$other.gpg\" ]; "
                "then rm -f \"$d/store/$other.gpg\"; "
                "ln -s \"$d/outside.txt\" \"$d/store/$other.gpg\"; fi\n"
                "printf '%s\\n' \"$in\"\n"));
  QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  const QRegularExpression rx(QStringLiteral("hit"));
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  const auto results = NativeGrep::scanStore(env, gpg, store, rx);
  QStringList lines;
  for (const auto &[entry, matches] : results) {
    lines << matches;
  }
  QCOMPARE(results.size(), 1);
  QVERIFY2(!lines.join(u'|').contains(QStringLiteral("outside")),
           qPrintable(lines.join(u'|')));

  // A folder on the way that is a link: not read with the store given.
  const QString real = tmp.filePath(QStringLiteral("real"));
  QVERIFY(QDir().mkpath(real));
  QVERIFY(write(QDir(real).filePath(QStringLiteral("c.gpg")), "C hit\n"));
  QVERIFY(QFile::link(real, QDir(store).filePath(QStringLiteral("linked"))));
  const QString viaLink = QDir(store).filePath(QStringLiteral("linked/c.gpg"));
  QVERIFY(
      NativeGrep::matchFile(env, gpg, viaLink, rx, nullptr, store).isEmpty());
  QCOMPARE(NativeGrep::matchFile(env, gpg, QDir(real).filePath("c.gpg"), rx),
           QStringList{QStringLiteral("\nC hit")});
  // The entry itself a link: never read through, store given or not.
  const QString linkedEntry = QDir(store).filePath(QStringLiteral("d.gpg"));
  QVERIFY(
      QFile::link(tmp.filePath(QStringLiteral("outside.txt")), linkedEntry));
  QVERIFY(NativeGrep::matchFile(env, gpg, linkedEntry, rx).isEmpty());
#endif
}

/**
 * @brief readRegularFileInStore() reads a file of the store spelled under
 *        the store or under the target of a linked store root, refuses
 *        anything under neither, and follows no folder link on the way, so
 *        a recipient list behind a folder swapped for a link is not read:
 *        Pass::getRecipientList() then finds none.
 */
void tst_util::storeListsAreReadWithoutFollowingAFolderLink() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString real = tmp.filePath(QStringLiteral("real"));
  const QString store = tmp.filePath(QStringLiteral("store"));
  const QString outside = tmp.filePath(QStringLiteral("outside"));
  QVERIFY(QDir().mkpath(real + QStringLiteral("/team")));
  QVERIFY(QDir().mkpath(outside));
  QVERIFY(QFile::link(real, store));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(write(real + QStringLiteral("/team/.gpg-id"), "TEAM\n"));
  QVERIFY(write(outside + QStringLiteral("/.gpg-id"), "MALLORY\n"));

  QCOMPARE(Util::readRegularFileInStore(
               store, store + QStringLiteral("/team/.gpg-id"), 100),
           std::optional<QByteArray>("TEAM\n"));
  // Spelled through the target of the linked store root, as
  // canonicalFilePath() gives it (on macOS /var itself is a link).
  QCOMPARE(Util::readRegularFileInStore(store,
                                        QFileInfo(real).canonicalFilePath() +
                                            QStringLiteral("/team/.gpg-id"),
                                        100),
           std::optional<QByteArray>("TEAM\n"));
  QVERIFY(!Util::readRegularFileInStore(
      store, outside + QStringLiteral("/.gpg-id"), 100));

  QVERIFY(QFile::link(outside, real + QStringLiteral("/shared")));
  const QString behindLink = store + QStringLiteral("/shared/.gpg-id");
  QVERIFY(Util::readRegularFile(behindLink, 100));
  QVERIFY(!Util::readRegularFileInStore(store, behindLink, 100));
  QVERIFY(Pass::getRecipientList(store + QStringLiteral("/shared/x.gpg"), store)
              .isEmpty());
  QCOMPARE(Pass::getRecipientList(store + QStringLiteral("/team/x.gpg"), store),
           QStringList{QStringLiteral("TEAM")});
#endif
}

/**
 * @brief readRegularFileUnder() reads a regular file below the root and
 *        follows no link on the way down: not the file, not a folder above
 *        it. A linked root itself is the user's setup and is followed. A
 *        path outside the root, a FIFO and a file over the limit are
 *        refused.
 */
void tst_util::readRegularFileUnderFollowsNoLinkBelowTheRoot() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString root = tmp.filePath(QStringLiteral("store"));
  const QString outside = tmp.filePath(QStringLiteral("outside"));
  QVERIFY(QDir().mkpath(root + QStringLiteral("/team/sub")));
  QVERIFY(QDir().mkpath(outside));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(write(root + QStringLiteral("/team/sub/a.gpg"), "inside"));
  QVERIFY(write(root + QStringLiteral("/top.gpg"), "top"));
  QVERIFY(write(outside + QStringLiteral("/a.gpg"), "outside"));

  QCOMPARE(Util::readRegularFileUnder(
               root, root + QStringLiteral("/team/sub/a.gpg"), 100),
           std::optional<QByteArray>("inside"));
  QCOMPARE(Util::readRegularFileUnder(root + QLatin1Char('/'),
                                      root + QStringLiteral("/team/sub/a.gpg"),
                                      100),
           std::optional<QByteArray>("inside"));
  QCOMPARE(
      Util::readRegularFileUnder(root, root + QStringLiteral("/top.gpg"), 100),
      std::optional<QByteArray>("top"));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/team/sub/a.gpg"), 3));
  // Not under the root, the root itself, a folder as the file, a missing
  // folder on the way.
  QVERIFY(!Util::readRegularFileUnder(root, outside + QStringLiteral("/a.gpg"),
                                      100));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/../outside/a.gpg"), 100));
  QVERIFY(!Util::readRegularFileUnder(root, root, 100));
  QVERIFY(
      !Util::readRegularFileUnder(root, root + QStringLiteral("/team"), 100));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/gone/a.gpg"), 100));
#ifndef Q_OS_WIN
  // A folder on the way that is a link, at either depth.
  QVERIFY(QFile::link(outside, root + QStringLiteral("/linked")));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/linked/a.gpg"), 100));
  QVERIFY(QFile::link(outside, root + QStringLiteral("/team/deep")));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/team/deep/a.gpg"), 100));
  // The file itself a link.
  QVERIFY(QFile::link(outside + QStringLiteral("/a.gpg"),
                      root + QStringLiteral("/team/b.gpg")));
  QVERIFY(!Util::readRegularFileUnder(
      root, root + QStringLiteral("/team/b.gpg"), 100));
  // A FIFO is refused without blocking.
  const QString fifo = root + QStringLiteral("/team/f.gpg");
  QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  QVERIFY(!Util::readRegularFileUnder(root, fifo, 100));
  // A linked root is followed.
  const QString linkedRoot = tmp.filePath(QStringLiteral("root-link"));
  QVERIFY(QFile::link(root, linkedRoot));
  QCOMPARE(Util::readRegularFileUnder(
               linkedRoot, linkedRoot + QStringLiteral("/team/sub/a.gpg"), 100),
           std::optional<QByteArray>("inside"));
#endif
}

void tst_util::grepScanStoreEmptyDirReturnsEmpty() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QRegularExpression rx(QStringLiteral(".*"));
  const QProcessEnvironment env;
  const auto results = NativeGrep::scanStore(
      env, QStringLiteral("/nonexistent/gpg"), tmp.path(), rx);
  QVERIFY(results.isEmpty());
}

/**
 * @brief cancel() does not wait for the file gpg is busy with: the flag the
 * worker polls makes Executor terminate that gpg, so a search stuck behind a
 * pinentry (here: a gpg that sleeps) ends within moments, not minutes.
 */
void tst_util::grepCancelEndsARunningGpg() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile store(tmp.filePath(QStringLiteral("entry.gpg")));
  QVERIFY(store.open(QIODevice::WriteOnly));
  store.write("not really encrypted");
  store.close();
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  QFile script(gpg);
  QVERIFY(script.open(QIODevice::WriteOnly));
  script.write("#!/bin/sh\nsleep 30\n");
  script.close();
  QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));

  NativeGrep grep;
  QSignalSpy finished(&grep, &NativeGrep::finished);
  QElapsedTimer elapsed;
  elapsed.start();
  grep.search(QStringLiteral("x"), false, gpg, tmp.path(),
              QProcessEnvironment::systemEnvironment());
  QTest::qWait(200); // let the worker start its gpg
  grep.cancel();
  QVERIFY2(finished.wait(10000), "the cancelled search must still report");
  QVERIFY2(elapsed.elapsed() < 10000,
           qPrintable(QStringLiteral("took %1 ms: gpg was not terminated")
                          .arg(elapsed.elapsed())));
  using GrepResults = QList<QPair<QString, QStringList>>;
  const auto results = finished.first().first().value<GrepResults>();
  QVERIFY(results.isEmpty());
#endif
}

/**
 * @brief Scan ANT-2026-OI3FLBKH: a match says which line it is in, so the
 *        results list can hide what the display panel hides. A match in
 *        the first line is marked as the password, one in a line holding a
 *        one-time password secret carries no text at all, and a long
 *        `name: value` line cut to a window keeps its name.
 */
void tst_util::grepMarksThePasswordAndOtpSecrets() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  const QString body = tmp.filePath(QStringLiteral("body.txt"));
  QFile script(gpg);
  QVERIFY(script.open(QIODevice::WriteOnly));
  // Next to the script, so no path is quoted into it.
  script.write("#!/bin/sh\ncat \"$(dirname \"$0\")/body.txt\"\n");
  script.close();
  QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  const auto write = [&body](const QString &text) {
    QFile f(body);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(text.toUtf8()) > 0;
  };
  const QString entry = tmp.filePath(QStringLiteral("e.gpg"));
  {
    // Read by matchFile() as the regular file it is; the stand-in prints
    // body.txt whatever it is given.
    QFile e(entry);
    QVERIFY(e.open(QIODevice::WriteOnly) && e.write("ciphertext") > 0);
  }
  const QRegularExpression rx(QStringLiteral("hit"));
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

  QVERIFY(
      write(QStringLiteral("pw hit\nnote hit\n"
                           "otpauth://totp/a?secret=JBSWY3DPEHPK3PXP&hit=1\n"
                           "totp: JBSWY3DPEHPK3PXP hit\n"
                           "key: ") +
            QString(300, u'x') + QStringLiteral("hit\n") +
            // The window starts inside the name.
            QStringLiteral("pin: ") + QString(46, u'x') +
            QStringLiteral("hit") + QString(300, u'y') +
            // A name too long to keep: none of the value is shown.
            QStringLiteral("\n") + QString(150, u'n') + QStringLiteral(": ") +
            QString(100, u'v') + QStringLiteral("hit") + QString(300, u'v') +
            QStringLiteral("\n")));
  const QStringList lines = NativeGrep::matchFile(env, gpg, entry, rx);
  QCOMPARE(lines.size(), 7);
  QVERIFY(NativeGrep::isPasswordMatch(lines.at(0)));
  QCOMPARE(NativeGrep::passwordMatchText(lines.at(0)),
           QStringLiteral("pw hit"));
  QCOMPARE(lines.at(1), QStringLiteral("note hit"));
  QVERIFY(!NativeGrep::isPasswordMatch(lines.at(1)));
  QVERIFY(NativeGrep::isOtpMarker(lines.at(2)));
  QVERIFY(NativeGrep::isOtpMarker(lines.at(3)));
  QVERIFY2(lines.at(4).startsWith(QStringLiteral("key: ") + QChar(0x2026)),
           qPrintable(lines.at(4)));
  QVERIFY(lines.at(4).contains(QStringLiteral("xhit")));
  QVERIFY2(lines.at(5).startsWith(QStringLiteral("pin: ")),
           qPrintable(lines.at(5)));
  QVERIFY(lines.at(5).contains(QStringLiteral("xhit")));
  QVERIFY(lines.at(5).size() <= NativeGrep::kMaxPreviewLength + 8);
  QVERIFY2(
      lines.at(6).startsWith(QString(NativeGrep::kMaxPreviewLength / 2, u'n') +
                             QChar(0x2026) + QStringLiteral(": ")),
      qPrintable(lines.at(6)));
  QVERIFY2(!lines.at(6).contains(u'v'), qPrintable(lines.at(6)));
  for (const QString &line : lines) {
    QVERIFY2(!line.contains(QStringLiteral("JBSWY3DP")), qPrintable(line));
  }

  // A first line that is itself the secret is no password to show either.
  QVERIFY(write(QStringLiteral("otpauth://totp/a?secret=JBSWY3DPEHPK3PXP&"
                               "hit=1\n")));
  const QStringList otp = NativeGrep::matchFile(env, gpg, entry, rx);
  QCOMPARE(otp.size(), 1);
  QVERIFY(NativeGrep::isOtpMarker(otp.first()));
  QVERIFY(!NativeGrep::isPasswordMatch(otp.first()));
#endif
}

/**
 * @brief A compressed entry can expand into millions of matching lines
 * within the plaintext limit, each a result and a row in the results list.
 * One entry gives at most kMaxMatchesPerEntry and a line saying there are
 * more; the store at most kMaxMatches, and the walk stops there.
 */
void tst_util::grepTakesABoundedNumberOfMatches() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  QFile script(gpg);
  QVERIFY(script.open(QIODevice::WriteOnly));
  // HITS matching lines per "decrypted" entry (150 unless set), empty lines
  // between them. One awk call, not a shell loop with a printf per line:
  // that loop took this test 80 seconds on OpenBSD, under 1 on FreeBSD.
  // Digits only: awk compares "i < n" as text when n is no number, which
  // stays true, and reads "150junk" as 150.
  script.write(
      "#!/bin/sh\nn=\"${HITS:-150}\"\n"
      "case \"$n\" in '' | *[!0-9]*) exit 0 ;; esac\n"
      "exec awk -v n=\"$n\" "
      "'BEGIN { for (i = 0; i < n; i++) printf \"hit %d\\n\\n\", i }'\n");
  script.close();
  QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  const QRegularExpression rx(QStringLiteral("hit"));
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();

  const QString store = tmp.filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  const auto entry = [&store](int i) {
    QFile f(QDir(store).filePath(
        QStringLiteral("e%1.gpg").arg(i, 4, 10, QChar('0'))));
    return f.open(QIODevice::WriteOnly) && f.write("x") == 1;
  };
  QVERIFY(entry(0));
  const QStringList one =
      NativeGrep::matchFile(env, gpg, QDir(store).filePath("e0000.gpg"), rx);
  QCOMPARE(one.size(), NativeGrep::kMaxMatchesPerEntry + 1);
  // The first line is the password: marked (isPasswordMatch()).
  QCOMPARE(NativeGrep::passwordMatchText(one.first()), QStringLiteral("hit 0"));
  for (const QString &line : one) {
    QVERIFY(line.size() <= NativeGrep::kMaxPreviewLength + 1);
  }
  QVERIFY2(NativeGrep::isMoreMarker(one.last()),
           "the last line is the marker, not a match");

  // Enough entries to pass the store-wide budget, and some to spare.
  const int entries =
      NativeGrep::kMaxMatches / (NativeGrep::kMaxMatchesPerEntry + 1) + 5;
  for (int i = 1; i < entries; ++i) {
    QVERIFY(entry(i));
  }
  // Matching lines only: the markers are not matches.
  const auto countMatches = [](const QList<QPair<QString, QStringList>> &rs) {
    qsizetype n = 0;
    for (const auto &pair : rs) {
      for (const QString &line : pair.second) {
        n += NativeGrep::isMoreMarker(line) ? 0 : 1;
      }
    }
    return n;
  };
  const auto results = NativeGrep::scanStore(env, gpg, store, rx);
  QCOMPARE(countMatches(results), qsizetype{NativeGrep::kMaxMatches});
  QVERIFY2(!results.isEmpty() && NativeGrep::isStoppedMarker(results.last()),
           "the walk stops at the budget and says so");
  QVERIFY(results.size() - 1 < entries);

  // One long matching line is shown as a preview, not copied whole. Below
  // a password line, so it is a plain match.
  {
    const QString longGpg = tmp.filePath(QStringLiteral("gpg-long"));
    QFile script(longGpg);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\nprintf 'pw\\n'; printf 'hit'; "
                 "dd if=/dev/zero bs=1000 count=100 "
                 "2>/dev/null | tr '\\0' x; printf '\\n'\n");
    script.close();
    QVERIFY(QFile::setPermissions(
        longGpg, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const QStringList lines = NativeGrep::matchFile(
        env, longGpg, QDir(store).filePath("e0000.gpg"), rx);
    QCOMPARE(lines.size(), 1);
    QCOMPARE(lines.first().size(), NativeGrep::kMaxPreviewLength + 1);
    QVERIFY(lines.first().startsWith(QStringLiteral("hitxxx")));
    QVERIFY(lines.first().endsWith(QChar(0x2026)));

    // A match far into the line: the preview is the part around it.
    QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
    script.write("#!/bin/sh\nprintf 'pw\\n'; "
                 "dd if=/dev/zero bs=1000 count=100 2>/dev/null | "
                 "tr '\\0' x; printf 'hit'; dd if=/dev/zero bs=1000 count=1 "
                 "2>/dev/null | tr '\\0' y; printf '\\n'\n");
    script.close();
    const QStringList far = NativeGrep::matchFile(
        env, longGpg, QDir(store).filePath("e0000.gpg"), rx);
    QCOMPARE(far.size(), 1);
    QCOMPARE(far.first().size(), NativeGrep::kMaxPreviewLength + 2);
    QVERIFY2(far.first().contains(QStringLiteral("xhity")),
             qPrintable(far.first()));
    QVERIFY(far.first().startsWith(QChar(0x2026)));
    QVERIFY(far.first().endsWith(QChar(0x2026)));

    // Characters outside the BMP on both sides, the window's edges falling
    // inside a surrogate pair: the preview keeps every pair whole.
    const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
    // The "x" puts the match an odd number of code units from the pairs
    // before it, so the window starts inside one and ends inside another.
    const QString wide = QStringLiteral("ab") + emoji.repeated(1000) +
                         QStringLiteral("xhit") + emoji.repeated(1000);
    const QString plain = tmp.filePath(QStringLiteral("wide.txt"));
    {
      QFile f(plain);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("pw\n" + wide.toUtf8() + '\n');
    }
    QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
    // Next to the script, so no path is quoted into it (TMPDIR may hold a
    // quote).
    script.write("#!/bin/sh\ncat \"$(dirname \"$0\")/wide.txt\"\n");
    script.close();
    const QStringList pairs = NativeGrep::matchFile(
        env, longGpg, QDir(store).filePath("e0000.gpg"), rx);
    QCOMPARE(pairs.size(), 1);
    const QString shown = pairs.first();
    QVERIFY2(shown.contains(QStringLiteral("hit")), qPrintable(shown));
    // Both edges fell inside a pair and took one more code unit, and "…"
    // stands on either side.
    QCOMPARE(shown.size(), NativeGrep::kMaxPreviewLength + 4);
    for (qsizetype i = 0; i < shown.size(); ++i) {
      if (shown.at(i).isHighSurrogate()) {
        QVERIFY2(
            i + 1 < shown.size() && shown.at(i + 1).isLowSurrogate(),
            qPrintable(QStringLiteral("lone high surrogate at %1").arg(i)));
      } else if (shown.at(i).isLowSurrogate()) {
        QVERIFY2(i > 0 && shown.at(i - 1).isHighSurrogate(),
                 qPrintable(QStringLiteral("lone low surrogate at %1").arg(i)));
      }
    }
  }

  // Exactly the budget, every entry whole: complete, no marker anywhere.
  QProcessEnvironment exact = env;
  exact.insert(QStringLiteral("HITS"),
               QString::number(NativeGrep::kMaxMatchesPerEntry));
  const QString whole = tmp.filePath(QStringLiteral("whole"));
  QVERIFY(QDir().mkpath(whole));
  const int wholeEntries =
      NativeGrep::kMaxMatches / NativeGrep::kMaxMatchesPerEntry;
  for (int i = 0; i < wholeEntries; ++i) {
    QFile f(QDir(whole).filePath(QStringLiteral("w%1.gpg").arg(i)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const auto complete = NativeGrep::scanStore(exact, gpg, whole, rx);
  QCOMPARE(complete.size(), wholeEntries);
  QCOMPARE(countMatches(complete), qsizetype{NativeGrep::kMaxMatches});
  for (const auto &pair : complete) {
    QVERIFY(!NativeGrep::isStoppedMarker(pair));
    QVERIFY(!NativeGrep::isMoreMarker(pair.second.last()));
  }

  // 70 a piece does not divide the budget: the entry it runs out in is cut
  // part-way and says there is more, and the walk says it stopped.
  QProcessEnvironment seventy = env;
  seventy.insert(QStringLiteral("HITS"), QStringLiteral("70"));
  const QString many = tmp.filePath(QStringLiteral("many"));
  QVERIFY(QDir().mkpath(many));
  for (int i = 0; i < NativeGrep::kMaxMatches / 70 + 5; ++i) {
    QFile f(QDir(many).filePath(QStringLiteral("m%1.gpg").arg(i)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const auto cut = NativeGrep::scanStore(seventy, gpg, many, rx);
  QCOMPARE(countMatches(cut), qsizetype{NativeGrep::kMaxMatches});
  QVERIFY(cut.size() >= 2 && NativeGrep::isStoppedMarker(cut.last()));
  const QStringList &partial = cut.at(cut.size() - 2).second;
  QVERIFY2(NativeGrep::isMoreMarker(partial.last()),
           "the entry cut short by the budget says so");
  QCOMPARE(partial.size() - 1, NativeGrep::kMaxMatches % 70);
#endif
}

void tst_util::grepImitatePassEmptyStoreEmitsEmpty() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  PassStoreGuard guard(QtPassSettings::getPassStore());
  QtPassSettings::setPassStore(tmp.path());

  TestPass pass;
  QSignalSpy spy(&pass, &Pass::finishedGrep);
  pass.Grep(QStringLiteral("anything"), false);
  // Wait up to 3 s for the background thread to emit
  QVERIFY2(spy.wait(TEST_SIGNAL_TIMEOUT_MS),
           "Timed out waiting for Pass::finishedGrep signal");
  QCOMPARE(spy.count(), 1);
  const auto results = spy[0][0].value<GrepResults>();
  QVERIFY(results.isEmpty());
}

void tst_util::grepImitatePassInvalidRegexEmitsEmpty() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  PassStoreGuard guard(QtPassSettings::getPassStore());
  QtPassSettings::setPassStore(tmp.path());

  TestPass pass;
  QSignalSpy spy(&pass, &Pass::finishedGrep);
  // An invalid regex (unmatched '[') must still emit an empty result
  pass.Grep(QStringLiteral("[invalid"), false);
  QVERIFY2(spy.wait(TEST_SIGNAL_TIMEOUT_MS),
           "Timed out waiting for Pass::finishedGrep signal");
  QCOMPARE(spy.count(), 1);
  const auto results = spy[0][0].value<GrepResults>();
  QVERIFY(results.isEmpty());
}

// ---------------------------------------------------------------------------
// SSH_AUTH_SOCK auto-probe tests (issue #543)
//
// RAII helper restores SSH_AUTH_SOCK + the override setting around each test
// so we don't pollute the developer's environment or each other's state.
// ---------------------------------------------------------------------------
namespace testutils {
class SshAuthSockGuard {
public:
  SshAuthSockGuard()
      : hadEnv_(qEnvironmentVariableIsSet("SSH_AUTH_SOCK")),
        prevEnv_(qgetenv("SSH_AUTH_SOCK")),
        prevOverride_(QtPassSettings::load().sshAuthSockOverride) {}
  ~SshAuthSockGuard() {
    if (hadEnv_) {
      qputenv("SSH_AUTH_SOCK", prevEnv_);
    } else {
      qunsetenv("SSH_AUTH_SOCK");
    }
    AppSettings s = QtPassSettings::load();
    s.sshAuthSockOverride = prevOverride_;
    QtPassSettings::save(s);
  }
  SshAuthSockGuard(const SshAuthSockGuard &) = delete;
  auto operator=(const SshAuthSockGuard &) -> SshAuthSockGuard & = delete;

private:
  bool hadEnv_;
  QByteArray prevEnv_;
  QString prevOverride_;
};
} // namespace testutils

/**
 * @brief getter/setter roundtrip for sshAuthSockOverride.
 */
void tst_util::sshAuthSockOverrideRoundtrip() {
  testutils::SshAuthSockGuard guard;
  const QString sentinel =
      QStringLiteral("/tmp/qtpass-test-sock-") + QUuid::createUuid().toString();
  AppSettings s = QtPassSettings::load();
  s.sshAuthSockOverride = sentinel;
  QtPassSettings::save(s);
  QCOMPARE(QtPassSettings::load().sshAuthSockOverride, sentinel);
  s = QtPassSettings::load();
  s.sshAuthSockOverride = QString{};
  QtPassSettings::save(s);
  QCOMPARE(QtPassSettings::load().sshAuthSockOverride, QString{});
}

/**
 * @brief default value of sshAuthSockOverride is empty.
 */
void tst_util::sshAuthSockOverrideEmptyByDefault() {
  testutils::SshAuthSockGuard guard;
  AppSettings s = QtPassSettings::load();
  s.sshAuthSockOverride = QString{};
  QtPassSettings::save(s);
  QCOMPARE(QtPassSettings::load().sshAuthSockOverride, QString{});
}

/**
 * @brief initialiseSshAuthSock leaves the env unchanged when SSH_AUTH_SOCK is
 *        already set.
 */
void tst_util::initialiseSshAuthSockHonoursExistingEnv() {
  testutils::SshAuthSockGuard guard;
  const QByteArray existing("/tmp/qtpass-existing-sock");
  qputenv("SSH_AUTH_SOCK", existing);
  // Even if an override is supplied, the existing env wins.
  SshAuthSock::initialise(QStringLiteral("/tmp/qtpass-override-sock"));
  QCOMPARE(qgetenv("SSH_AUTH_SOCK"), existing);
}

/**
 * @brief initialiseSshAuthSock applies the user-supplied override when env is
 *        unset.
 */
void tst_util::initialiseSshAuthSockUsesOverride() {
  testutils::SshAuthSockGuard guard;
  qunsetenv("SSH_AUTH_SOCK");
  const QString override = QStringLiteral("/tmp/qtpass-override-sock");
  SshAuthSock::initialise(override);
  QCOMPARE(qgetenv("SSH_AUTH_SOCK"), override.toUtf8());
}

/**
 * @brief With env unset and no override, initialiseSshAuthSock either probes
 *        gpgconf successfully (CI may have it installed) or leaves env empty.
 *        Both outcomes are valid; the test verifies it doesn't crash and
 *        the resulting state is consistent.
 */
void tst_util::initialiseSshAuthSockNoOverrideNoEnvProbes() {
  testutils::SshAuthSockGuard guard;
  qunsetenv("SSH_AUTH_SOCK");
  SshAuthSock::initialise();
  // Either gpgconf set it (non-empty), or it stayed empty. Both fine.
  // The contract is: never crash, never set garbage.
  const QByteArray result = qgetenv("SSH_AUTH_SOCK");
  if (!result.isEmpty()) {
    // If anything was set, it should look like a path (start with /).
    QVERIFY2(result.startsWith('/'),
             qPrintable(QStringLiteral("Probed value should be a path: ") +
                        QString::fromUtf8(result)));
  }
}

/**
 * @brief An explicit override is adopted verbatim — no ssh-add validation
 *        runs against it. The user explicitly asked for THIS path, so
 *        QtPass trusts it even if no agent is currently listening (e.g.
 *        the user starts their agent after launching QtPass).
 */
void tst_util::initialiseSshAuthSockOverrideSkipsAgentValidation() {
  testutils::SshAuthSockGuard guard;
  qunsetenv("SSH_AUTH_SOCK");
  // A path that almost certainly has no listener — validation would fail.
  // Override should win regardless.
  const QString deadSocket =
      QStringLiteral("/tmp/qtpass-deliberately-dead-sock-") +
      QUuid::createUuid().toString();
  SshAuthSock::initialise(deadSocket);
  QCOMPARE(qgetenv("SSH_AUTH_SOCK"), deadSocket.toUtf8());
}

/**
 * @brief An empty override string should not be treated as a "set" override —
 *        it should fall through to the auto-probe.
 */
void tst_util::initialiseSshAuthSockEmptyOverrideFallsThrough() {
  testutils::SshAuthSockGuard guard;
  qunsetenv("SSH_AUTH_SOCK");
  SshAuthSock::initialise();
  // After calling: SSH_AUTH_SOCK is either set by gpgconf probe or unset.
  // Both are acceptable; importantly, it must NOT be set to the empty string.
  if (qEnvironmentVariableIsSet("SSH_AUTH_SOCK")) {
    QVERIFY(!qgetenv("SSH_AUTH_SOCK").isEmpty());
  }
}

/**
 * @brief isPathInStore returns true when the candidate is the store root or
 *        a path strictly inside it.
 */
void tst_util::isPathInStoreHappyPath() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  // Root itself.
  QVERIFY(PathValidator::isPathInStore(root, root));
  // A child file (not yet existing).
  QVERIFY(PathValidator::isPathInStore(root, root + "/foo.gpg"));
  // A grandchild.
  QDir(root).mkpath("nested/dir");
  QVERIFY(PathValidator::isPathInStore(root, root + "/nested/dir/bar.gpg"));
  // Below two folders that do not exist yet, as "a/b/entry" typed into Add
  // password: cdUp() could not climb through the missing ones.
  QVERIFY(PathValidator::isPathInStore(root, root + "/new1/new2/baz.gpg"));
  QCOMPARE(PathValidator::storeRelativePath(root, root + "/new1/new2/baz.gpg"),
           std::optional<QString>(QStringLiteral("new1/new2/baz.gpg")));
  QVERIFY(!PathValidator::isPathInStore(
      root, root + "/new1/new2/../../../outside.gpg"));
}

/**
 * @brief User-typed names containing .. components must not resolve outside
 *        the store.
 */
void tst_util::isPathInStoreRejectsDotDotEscape() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  QVERIFY(!PathValidator::isPathInStore(root, root + "/../escape.gpg"));
  QVERIFY(!PathValidator::isPathInStore(root, root + "/sub/../../escape.gpg"));
  QVERIFY(!PathValidator::isPathInStore(
      root, root + "/../" + QFileInfo(root).fileName() + "-sibling/file"));
}

/**
 * @brief Absolute paths outside the store must be rejected.
 */
void tst_util::isPathInStoreRejectsAbsoluteOutside() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  QVERIFY(!PathValidator::isPathInStore(root, QStringLiteral("/etc/passwd")));
  QVERIFY(!PathValidator::isPathInStore(root,
                                        QStringLiteral("/tmp/elsewhere.gpg")));
}

/**
 * @brief A symlink inside the store pointing outside must be rejected
 *        because canonicalisation resolves the link.
 */
void tst_util::isPathInStoreRejectsSymlinkEscape() {
#ifdef Q_OS_WIN
  QSKIP("symlink creation requires elevation on Windows");
#else
  QTemporaryDir store;
  QTemporaryDir outside;
  QVERIFY(store.isValid());
  QVERIFY(outside.isValid());
  const QString root = store.path();
  // Create a symlink inside the store that points to a path outside.
  const QString linkPath = root + "/escape";
  QVERIFY(QFile::link(outside.path(), linkPath));
  // Path itself, and any child under it, must be rejected.
  QVERIFY(!PathValidator::isPathInStore(root, linkPath));
  QVERIFY(!PathValidator::isPathInStore(root, linkPath + "/sneaky.gpg"));
#endif
}

/**
 * @brief A not-yet-existing child whose parent is inside the store is
 *        accepted — this is the common "create new password" case.
 */
void tst_util::isPathInStoreAllowsNewChild() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  QDir(root).mkpath("sub");
  QVERIFY(PathValidator::isPathInStore(root, root + "/sub/new-file.gpg"));
  QVERIFY(
      PathValidator::isPathInStore(root, root + "/sub/deeper/yet-deeper.gpg"));
}

/**
 * @brief Empty arguments are rejected without crashing.
 */
void tst_util::isPathInStoreRejectsEmptyArgs() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  QVERIFY(!PathValidator::isPathInStore(QString(), store.path() + "/foo"));
  QVERIFY(!PathValidator::isPathInStore(store.path(), QString()));
  QVERIFY(!PathValidator::isPathInStore(QString(), QString()));
  // Non-existent root.
  QVERIFY(!PathValidator::isPathInStore(QStringLiteral("/no/such/dir"),
                                        QStringLiteral("/no/such/dir/foo")));
}

/**
 * @brief storeRelativePath() places what isPathInStore() accepts, from the
 *        same canonical pair: empty for the root, the rest below it, a new
 *        child included, and the same name for a store root reached
 *        through a link and a candidate spelled through its target.
 */
void tst_util::storeRelativePathFollowsTheCheck() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  QVERIFY(QDir(root).mkpath(QStringLiteral("team")));
  QCOMPARE(PathValidator::storeRelativePath(root, root), QString());
  QCOMPARE(PathValidator::storeRelativePath(root, root + "/team"),
           QStringLiteral("team"));
  QCOMPARE(PathValidator::storeRelativePath(root, root + "/team/new/x.gpg"),
           QStringLiteral("team/new/x.gpg"));
  QCOMPARE(PathValidator::storeRelativePath(root, root + "/team/../team/"),
           QStringLiteral("team"));
  QVERIFY(!PathValidator::storeRelativePath(root, root + "/../escape"));
  QVERIFY(!PathValidator::storeRelativePath(root, root + "-other"));
#ifndef Q_OS_WIN
  QTemporaryDir links;
  QVERIFY(links.isValid());
  const QString linkedRoot = QDir(links.path()).filePath("store");
  QVERIFY(QFile::link(root, linkedRoot));
  const QString canonical = QFileInfo(root).canonicalFilePath();
  QCOMPARE(PathValidator::storeRelativePath(linkedRoot, canonical + "/team"),
           QStringLiteral("team"));
  QCOMPARE(PathValidator::storeRelativePath(root, linkedRoot + "/team"),
           QStringLiteral("team"));
#endif
}

/**
 * @brief isTargetSpelled() flags a path under a linked root's target that is
 *        not under the root as configured; the configured spelling, a path
 *        outside the store, a relative one, or a root that is no link are not.
 */
void tst_util::isTargetSpelledNamesOnlyTheTargetSpelling() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString root = store.path();
  QVERIFY(!PathValidator::isTargetSpelled(root, root + "/team/e.gpg"));
  QVERIFY(!PathValidator::isTargetSpelled(root, QStringLiteral("team/e.gpg")));
#ifndef Q_OS_WIN
  QTemporaryDir links;
  QVERIFY(links.isValid());
  const QString linked = QDir(links.path()).filePath("store");
  QVERIFY(QFile::link(root, linked));
  const QString canonical = QFileInfo(root).canonicalFilePath();
  QVERIFY(PathValidator::isTargetSpelled(linked, canonical + "/team/e.gpg"));
  QVERIFY(PathValidator::isTargetSpelled(linked, canonical));
  QVERIFY(!PathValidator::isTargetSpelled(linked, linked + "/team/e.gpg"));
  QVERIFY(!PathValidator::isTargetSpelled(linked + "/", linked + "/team"));
  QVERIFY(!PathValidator::isTargetSpelled(linked, canonical + "-other/x"));
  QVERIFY(!PathValidator::isTargetSpelled(linked, QStringLiteral("team")));
#endif
}

/**
 * @brief A .gpg-id that cannot be written must not be half-written: the
 *        previous list stays, the caller hears about it, and nothing gets
 *        signed or re-encrypted to a truncated list.
 */
void tst_util::writeGpgIdFileKeepsTheOldListWhenTheWriteFails() {
#ifdef Q_OS_WIN
  QSKIP("relies on Unix directory permissions");
#else
  if (::geteuid() == 0)
    QSKIP("root writes anywhere");
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const QString gpgIdFile = tempDir.path() + "/.gpg-id";
  {
    QFile old(gpgIdFile);
    QVERIFY(old.open(QIODevice::WriteOnly));
    old.write("OLDKEY0000000000\n");
  }
  // A read-only directory: the staged temporary the write needs cannot be
  // created, which is the same failure a full disk produces at the end.
  QVERIFY(QFile::setPermissions(tempDir.path(),
                                QFile::ReadOwner | QFile::ExeOwner));
  UserInfo user;
  user.key_id = QStringLiteral("NEWKEY0000000000");
  user.enabled = true;
  user.have_secret = true;
  ImitatePass pass;
  QSignalSpy criticals(&pass, &Pass::critical);
  const bool written = pass.writeGpgIdFile(gpgIdFile, {user});
  QFile::setPermissions(tempDir.path(),
                        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  QVERIFY2(!written, "a failed write must be reported as such");
  QCOMPARE(criticals.count(), 1);
  QFile check(gpgIdFile);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("OLDKEY0000000000\n"));
#endif
}

/**
 * @brief The permissions set on the QSaveFile before commit() must not get
 *        in the way of the next write: on Windows setPermissions() maps to
 *        the read-only attribute (and, with NTFS permission lookup on, to
 *        ACLs), and a .gpg-id left read-only would make the next commit()'s
 *        rename fail. Write twice, expect the second list, expect a file
 *        QtPass can still write to. This runs on every CI platform.
 */
void tst_util::writeGpgIdFileCanBeWrittenAgainAfterLockingDown() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const QString gpgIdFile = tempDir.path() + "/.gpg-id";
  UserInfo alice;
  alice.key_id = QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  alice.enabled = true;
  alice.have_secret = true;
  UserInfo bob = alice;
  bob.key_id = QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  ImitatePass pass;
  QVERIFY(pass.writeGpgIdFile(gpgIdFile, {alice}));
  QVERIFY(pass.writeGpgIdFile(gpgIdFile, {alice, bob}));
  QVERIFY(pass.writeGpgIdFile(gpgIdFile, {bob}));
  QFile check(gpgIdFile);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), (bob.key_id + "\n").toUtf8());
  check.close();
  const QFileInfo info(gpgIdFile);
  QVERIFY2(info.isReadable() && info.isWritable(),
           "the .gpg-id must stay readable and writable for its owner");
  QVERIFY2(QFile::permissions(gpgIdFile).testFlag(QFile::WriteOwner),
           "WriteOwner must survive the lock-down");
  QVERIFY2(QFile::remove(gpgIdFile), "and it must still be removable");
}

/**
 * @brief writeGpgIdFile should lock the produced .gpg-id to owner-only
 *        permissions, regardless of the process umask. On Windows
 *        setPermissions is best-effort and Qt's Unix-permission bits don't
 *        round-trip, so the assertion is Unix-only.
 */
void tst_util::writeGpgIdFileSetsOwnerOnlyPerms() {
#ifdef Q_OS_WIN
  QSKIP("Unix permission bits don't round-trip through Qt on Windows");
#else
  QTemporaryDir tempDir;
  QVERIFY2(tempDir.isValid(), "tempDir should be valid after creation");
  const QString gpgIdFile = tempDir.path() + "/.gpg-id";

  // Force a permissive umask so we know the close() would have produced
  // 0644 in the absence of our setPermissions call.
  const mode_t oldUmask = ::umask(0022);

  UserInfo user;
  user.key_id = QStringLiteral("ABCDEF1234567890");
  user.enabled = true;
  user.have_secret = true;
  QList<UserInfo> users{user};

  ImitatePass pass;
  QVERIFY(pass.writeGpgIdFile(gpgIdFile, users));

  ::umask(oldUmask);

  QVERIFY2(QFile::exists(gpgIdFile),
           "gpg id file must exist after writeGpgIdFile");
  const QFile::Permissions perms = QFile(gpgIdFile).permissions();
  QVERIFY2(perms.testFlag(QFile::ReadOwner), "expected ReadOwner to be set");
  QVERIFY2(perms.testFlag(QFile::WriteOwner), "expected WriteOwner to be set");
  QVERIFY2(!perms.testFlag(QFile::ReadGroup), "expected ReadGroup to be unset");
  QVERIFY2(!perms.testFlag(QFile::WriteGroup),
           "expected WriteGroup to be unset");
  QVERIFY2(!perms.testFlag(QFile::ReadOther), "expected ReadOther to be unset");
  QVERIFY2(!perms.testFlag(QFile::WriteOther),
           "expected WriteOther to be unset");
  QVERIFY2(!perms.testFlag(QFile::ExeOwner), "expected ExeOwner to be unset");
  QVERIFY2(!perms.testFlag(QFile::ExeGroup), "expected ExeGroup to be unset");
  QVERIFY2(!perms.testFlag(QFile::ExeOther), "expected ExeOther to be unset");
#endif
}

// ---------------------------------------------------------------------------
// Util::sshAuthSockOverrideStatus tests
//
// Backs the Settings dialog soft-warning logic added in #1439. The dialog
// shows a non-blocking warning when the user-typed override path is bogus
// (missing, unreadable, or not a Unix domain socket) but still saves the
// value as entered. These tests drive the pure validation function directly
// so we don't need a Qt event loop / QMessageBox spy.
// ---------------------------------------------------------------------------

/**
 * @brief A non-existent path is classified DoesNotExist.
 */
void tst_util::sshAuthSockOverrideStatusDoesNotExist() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir should be valid");
  QCOMPARE(SshAuthSock::overrideStatus(tmp.path() + "/no-such-socket"),
           SshAuthSock::OverrideStatus::DoesNotExist);
}

/**
 * @brief A regular file that exists but isn't a Unix domain socket is
 *        rejected on Unix. Skipped on Windows where the socket check is a
 *        no-op (ssh-agent uses a named pipe there).
 */
void tst_util::sshAuthSockOverrideStatusRegularFileRejected() {
#ifdef Q_OS_WIN
  QSKIP("socket-type check is Unix-only");
#else
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir should be valid");
  const QString filePath = tmp.path() + "/regular-file";
  QFile f(filePath);
  QVERIFY2(f.open(QIODevice::WriteOnly), "should be able to create a file");
  f.close();
  QCOMPARE(SshAuthSock::overrideStatus(filePath),
           SshAuthSock::OverrideStatus::NotUnixDomainSocket);
#endif
}

/**
 * @brief A file that exists but has no read permission is classified
 *        NotReadable. Skipped on Windows because Qt's permission bits
 *        don't round-trip the same way.
 */
void tst_util::sshAuthSockOverrideStatusNotReadable() {
#ifdef Q_OS_WIN
  QSKIP("Unix permission bits don't round-trip on Windows");
#else
  // Root user on Linux ignores read-mode bits, so the test would
  // falsely return Valid. Skip in that case.
  if (::geteuid() == 0) {
    QSKIP("root sees all files as readable; skip");
  }
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir should be valid");
  const QString filePath = tmp.path() + "/unreadable";
  QFile f(filePath);
  QVERIFY2(f.open(QIODevice::WriteOnly), "should be able to create a file");
  f.close();
  QVERIFY2(QFile::setPermissions(filePath, QFile::Permissions{}),
           "should be able to chmod 0 on the file");
  QCOMPARE(SshAuthSock::overrideStatus(filePath),
           SshAuthSock::OverrideStatus::NotReadable);
  // Restore something so QTemporaryDir can clean up.
  QFile::setPermissions(filePath, QFile::ReadOwner | QFile::WriteOwner);
#endif
}

/**
 * @brief A real Unix domain socket (bind(2)) is classified Valid.
 *        Unix-only.
 */
void tst_util::sshAuthSockOverrideStatusValid() {
#ifdef Q_OS_WIN
  QSKIP("socket creation API differs on Windows");
#else
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir should be valid");
  const QString sockPath = tmp.path() + "/agent.sock";
  const QByteArray sockBytes = sockPath.toLocal8Bit();

  // sun_path is typically 108 bytes on Linux; QTemporaryDir gives us a
  // short /tmp/qttest_XXXXXX prefix, so this should fit easily.
  QVERIFY2(sockBytes.size() < static_cast<int>(sizeof(sockaddr_un{}.sun_path)),
           "socket path too long for sockaddr_un");

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  QVERIFY2(fd >= 0, "socket(AF_UNIX) failed");

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sockBytes.constData(),
              static_cast<size_t>(sockBytes.size()));

  const int br = ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
  if (br != 0) {
    ::close(fd);
    QFAIL("bind(AF_UNIX) failed");
  }

  QCOMPARE(SshAuthSock::overrideStatus(sockPath),
           SshAuthSock::OverrideStatus::Valid);

  ::close(fd);
  // QTemporaryDir will rm -rf the directory on destruction, removing the
  // socket file along with it.
#endif
}

void tst_util::readTemplatesNoFile() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(result.isEmpty(), "missing .templates file must return empty hash");
}

void tst_util::readTemplatesSingleSection() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text),
           ".templates must open");
  QTextStream out(&f);
  out << "[login]\nusername\npassword\n";
  f.close();

  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(result.size() == 1, "one section expected");
  QVERIFY2(result.contains("login"), "section 'login' must be present");
  QCOMPARE(result.value("login"), QStringList({"username", "password"}));
}

void tst_util::readTemplatesMultipleSections() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text),
           ".templates must open");
  QTextStream out(&f);
  out << "[web]\nurl\nusername\n\n[ssh]\nhost\nport\n";
  f.close();

  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(result.size() == 2, "two sections expected");
  QCOMPARE(result.value("web"), QStringList({"url", "username"}));
  QCOMPARE(result.value("ssh"), QStringList({"host", "port"}));
}

/**
 * @brief A "# secret:" line names the fields a template marks secret: comma
 *        separated, trimmed, "secret" in any case and spacing; empty names,
 *        field lines and other comments name nothing.
 */
void tst_util::templateSecretMarkerLines() {
  const QString text = QStringLiteral("login\n"
                                      "# secret: pin, cvv\n"
                                      "#SECRET:tan\n"
                                      "  #  Secret :  , iban ,\n"
                                      "# secrets: notamarker\n"
                                      "# a comment: about secrets\n"
                                      "secret: notacomment\n"
                                      "#secret:\n");
  QCOMPARE(TemplateIO::secretFieldsIn(text),
           (QStringList{QStringLiteral("pin"), QStringLiteral("cvv"),
                        QStringLiteral("tan"), QStringLiteral("iban")}));
  QVERIFY(TemplateIO::secretFieldsIn(QString()).isEmpty());
}

/**
 * @brief Scan ANT-2026-L7230TCC, second half: a template field written with
 *        a colon, `Card: PIN`, is a field the entry reads as `Card` (the
 *        value is `PIN: 4821`). Its `# secret: Card: PIN` mark named
 *        `Card: PIN`, which no field is called, so nothing was hidden. A
 *        mark now ends at its first colon too, and names the field the
 *        entry has.
 */
void tst_util::aSecretMarkWithAColonNamesTheFieldAsAnEntryReadsIt() {
  const QStringList marks =
      TemplateIO::secretFieldsIn(QStringLiteral("Card: PIN\n"
                                                "# secret: Card: PIN, cvv\n"
                                                "# secret: : nothing\n"));
  QCOMPARE(marks, (QStringList{QStringLiteral("Card"), QStringLiteral("cvv")}));
  const FileContent entry = FileContent::parse(
      QStringLiteral("hunter2\nCard: PIN: 4821\n"), {}, true);
  const NamedValues fields = entry.getNamedValues();
  QCOMPARE(fields.size(), 1);
  QCOMPARE(fields.first().name, QStringLiteral("Card"));
  QVERIFY(FileContent::isSecretFieldName(fields.first().name, marks));
}

/**
 * @brief The store's .templates marks secrets in any of its sections, and
 *        the marker line is a comment there: no field of its section, as for
 *        QtPass 1.8. No file, no marks.
 */
void tst_util::readSecretFieldsFromEverySection() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QVERIFY(TemplateIO::readSecretFields(tmp.path()).isEmpty());
  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text),
           ".templates must open");
  QTextStream out(&f);
  out << "[bank]\nlogin\npin\n# secret: pin\n\n[server]\nhost\n"
         "# secret: root password, recovery code\n";
  f.close();

  QCOMPARE(TemplateIO::readSecretFields(tmp.path()),
           (QStringList{QStringLiteral("pin"), QStringLiteral("root password"),
                        QStringLiteral("recovery code")}));
  const auto templates = TemplateIO::readTemplates(tmp.path());
  QCOMPARE(templates.value(QStringLiteral("bank")),
           (QStringList{QStringLiteral("login"), QStringLiteral("pin")}));
  QCOMPARE(templates.value(QStringLiteral("server")),
           QStringList{QStringLiteral("host")});
}

/**
 * @brief The template in the settings gives its fields without its comment
 *        lines, a "# secret:" line included; other lines stay as written.
 */
void tst_util::templateFieldsSkipCommentLines() {
  QCOMPARE(TemplateIO::fieldsIn(QStringLiteral("login\n# secret: pin\nurl\n"
                                               "\n  # note\npin")),
           (QStringList{QStringLiteral("login"), QStringLiteral("url"),
                        QString(), QStringLiteral("pin")}));
}

/**
 * @brief A template gives at most as many fields as an entry: each becomes a
 *        row of widgets in the password dialog, and a store's .templates of
 *        tens of thousands of one-letter lines froze Add password for half a
 *        minute (scan finding ANT-2026-8WAS09ZR). Empty lines between them
 *        are not fields and do not count; a line of blanks is a row, so it
 *        does.
 */
void tst_util::templateFieldsAreCappedLikeAnEntrys() {
  const QString text =
      QStringLiteral("a\n\n").repeated(FileContent::kMaxNamedFields + 500) +
      QStringLiteral("last");
  const QStringList fields = TemplateIO::fieldsIn(text);
  const auto named =
      std::count_if(fields.cbegin(), fields.cend(),
                    [](const QString &f) { return !f.isEmpty(); });
  QCOMPARE(named, FileContent::kMaxNamedFields);
  QVERIFY(!fields.contains(QStringLiteral("last")));
  QCOMPARE(fields.size(), 2 * FileContent::kMaxNamedFields);

  const QStringList few = TemplateIO::fieldsIn(
      QStringLiteral("a\n").repeated(FileContent::kMaxNamedFields - 1) +
      QStringLiteral("last"));
  QCOMPARE(few.size(), FileContent::kMaxNamedFields);
  QCOMPARE(few.last(), QStringLiteral("last"));

  // A line of blanks is a row in the dialog too, so it counts.
  const QStringList blanks = TemplateIO::fieldsIn(
      QStringLiteral(" \n").repeated(FileContent::kMaxNamedFields + 500));
  QCOMPARE(blanks.size(), FileContent::kMaxNamedFields);
}

void tst_util::readTemplatesEmptySectionIgnored() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text),
           ".templates must open");
  QTextStream out(&f);
  out << "[]\nfield\n[valid]\nkey\n";
  f.close();

  QTest::ignoreMessage(
      QtWarningMsg, QRegularExpression("Empty template section in "
                                       "\\.templates file, ignoring fields"));
  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(!result.contains(""), "empty section name must be ignored");
  QVERIFY2(result.contains("valid"), "valid section must still be parsed");
}

void tst_util::readTemplatesCommentsIgnored() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text),
           ".templates must open");
  QTextStream out(&f);
  out << "# top-level comment\n[section]\n# inline comment\nfield\n";
  f.close();

  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(result.contains("section"), "section must be parsed");
  QCOMPARE(result.value("section"), QStringList({"field"}));
}

void tst_util::writeTemplatesRoundTrip() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QHash<QString, QStringList> original;
  original.insert("login", {"username", "password"});
  original.insert("ssh", {"host", "port"});

  QVERIFY2(TemplateIO::writeTemplates(tmp.path(), original),
           "write must succeed");
  auto roundTripped = TemplateIO::readTemplates(tmp.path());
  QCOMPARE(roundTripped.value("login"), original.value("login"));
  QCOMPARE(roundTripped.value("ssh"), original.value("ssh"));
}

void tst_util::writeTemplatesEmptyHash() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QHash<QString, QStringList> empty;
  QVERIFY2(TemplateIO::writeTemplates(tmp.path(), empty),
           "write of empty hash must succeed");
  auto result = TemplateIO::readTemplates(tmp.path());
  QVERIFY2(result.isEmpty(), "reading back empty write must yield empty hash");
}

void tst_util::writeTemplatesSortedKeys() {
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "tmp dir must be valid");
  QHash<QString, QStringList> tmpl;
  tmpl.insert("zebra", {"z"});
  tmpl.insert("alpha", {"a"});
  QVERIFY2(TemplateIO::writeTemplates(tmp.path(), tmpl), "write must succeed");

  QFile f(QDir(tmp.path()).filePath(".templates"));
  QVERIFY2(f.open(QIODevice::ReadOnly | QIODevice::Text),
           ".templates must open");
  QString content = QString::fromUtf8(f.readAll());
  f.close();
  QVERIFY2(content.indexOf("[alpha]") != -1,
           "[alpha] section must be present in written file");
  QVERIFY2(content.indexOf("[zebra]") != -1,
           "[zebra] section must be present in written file");
  QVERIFY2(content.indexOf("[alpha]") < content.indexOf("[zebra]"),
           "sections must be written in alphabetical order");
}

void tst_util::getFolderTemplateInCurrent() {
  QTemporaryDir store;
  QVERIFY2(store.isValid(), "store dir must be valid");
  QDir storeDir(store.path());
  storeDir.mkdir("sub");
  const QString subPath = storeDir.filePath("sub");

  QFile f(QDir(subPath).filePath(".default_template"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text), "file must open");
  QTextStream out(&f);
  out << "mytemplate\n";
  f.close();

  QString result = TemplateIO::getFolderTemplate(subPath, store.path());
  QCOMPARE(result, QStringLiteral("mytemplate"));
}

void tst_util::getFolderTemplateInParent() {
  QTemporaryDir store;
  QVERIFY2(store.isValid(), "store dir must be valid");
  QDir storeDir(store.path());
  storeDir.mkpath("a/b");
  const QString deepPath = storeDir.filePath("a/b");

  QFile f(QDir(storeDir.filePath("a")).filePath(".default_template"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text), "file must open");
  QTextStream out(&f);
  out << "parenttemplate\n";
  f.close();

  QString result = TemplateIO::getFolderTemplate(deepPath, store.path());
  QCOMPARE(result, QStringLiteral("parenttemplate"));
}

void tst_util::getFolderTemplateNoneFound() {
  QTemporaryDir store;
  QVERIFY2(store.isValid(), "store dir must be valid");
  QDir storeDir(store.path());
  storeDir.mkdir("sub");
  const QString subPath = storeDir.filePath("sub");

  QString result = TemplateIO::getFolderTemplate(subPath, store.path());
  QVERIFY2(result.isEmpty(), "no .default_template must return empty string");
}

void tst_util::getFolderTemplateCommentIgnored() {
  QTemporaryDir store;
  QVERIFY2(store.isValid(), "store dir must be valid");
  QDir storeDir(store.path());
  storeDir.mkdir("sub");
  const QString subPath = storeDir.filePath("sub");

  QFile f(QDir(subPath).filePath(".default_template"));
  QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Text), "file must open");
  QTextStream out(&f);
  out << "# this is a comment\n";
  f.close();

  QString result = TemplateIO::getFolderTemplate(subPath, store.path());
  QVERIFY2(result.isEmpty(),
           ".default_template with only a comment must return empty string");
}

/**
 * @brief Template files come from whoever shares the store: a link (to a
 * device that never ends, say) or a file far beyond a template's size is
 * not read at all, rather than read into memory on the GUI thread.
 */
void tst_util::templateFilesMustBeRegularAndSmall() {
#ifdef Q_OS_WIN
  QSKIP("uses symbolic links to /dev/zero");
#else
  QTemporaryDir store;
  QVERIFY(store.isValid());
  QDir storeDir(store.path());
  QVERIFY(storeDir.mkdir("sub"));
  const QString subPath = storeDir.filePath("sub");
  QVERIFY(QFile::link(QStringLiteral("/dev/zero"),
                      QDir(subPath).filePath(".default_template")));
  QVERIFY(QFile::link(QStringLiteral("/dev/zero"),
                      storeDir.filePath(".templates")));
  QVERIFY(TemplateIO::getFolderTemplate(subPath, store.path()).isEmpty());
  QVERIFY(TemplateIO::readTemplates(store.path()).isEmpty());

  // A link to a proper template file is not read either: a link inside the
  // store is not part of it.
  QVERIFY(QFile::remove(QDir(subPath).filePath(".default_template")));
  QFile real(storeDir.filePath("elsewhere"));
  QVERIFY(real.open(QIODevice::WriteOnly));
  real.write("linked\n");
  real.close();
  QVERIFY(QFile::link(real.fileName(),
                      QDir(subPath).filePath(".default_template")));
  QVERIFY(TemplateIO::getFolderTemplate(subPath, store.path()).isEmpty());

  // A UTF-8 byte order mark (older Notepad) is not part of the name.
  QVERIFY(QFile::remove(QDir(subPath).filePath(".default_template")));
  QFile bom(QDir(subPath).filePath(".default_template"));
  QVERIFY(bom.open(QIODevice::WriteOnly));
  bom.write("\xEF\xBB\xBFwithbom\n");
  bom.close();
  QCOMPARE(TemplateIO::getFolderTemplate(subPath, store.path()),
           QStringLiteral("withbom"));

  // One huge line: not a template name.
  QVERIFY(QFile::remove(QDir(subPath).filePath(".default_template")));
  QFile big(QDir(subPath).filePath(".default_template"));
  QVERIFY(big.open(QIODevice::WriteOnly));
  big.write(QByteArray(200 * 1024, 'a'));
  big.close();
  QVERIFY(TemplateIO::getFolderTemplate(subPath, store.path()).isEmpty());
#endif
}

/**
 * @brief normalizeFolder — explicit contract tests for normalizeFolderPath.
 *
 * normalizeFolderPath always appends '/' when the path does not already end
 * with one. It never calls QDir::toNativeSeparators(), so the result always
 * uses forward slashes regardless of the host platform.
 */
void tst_util::normalizeFolder() {
  // Already-normalized path ending in '/' -> idempotent (no double slash).
  QCOMPARE(Util::normalizeFolderPath(QStringLiteral("/home/user/store/")),
           QStringLiteral("/home/user/store/"));

  // Path NOT ending in '/' -> slash appended.
  QCOMPARE(Util::normalizeFolderPath(QStringLiteral("/home/user/store")),
           QStringLiteral("/home/user/store/"));

  // Empty string -> "/" (single forward slash).
  QCOMPARE(Util::normalizeFolderPath(QString()), QStringLiteral("/"));

  // Path ending in backslash: '\\' is NOT '/', so '/' is appended after it.
  // Callers needing clean separators should run QDir::cleanPath() first.
  QString backslashPath = QStringLiteral("C:\\Users\\test");
  QString result = Util::normalizeFolderPath(backslashPath);
  QVERIFY2(result.endsWith('/'),
           "normalizeFolderPath must append '/' even after a backslash");
  QCOMPARE(result, QStringLiteral("C:\\Users\\test/"));
}

bool tst_util::runGit(const QString &gitExe, const QString &dir,
                      const QStringList &args, QString *out) {
  QProcess proc;
  proc.setWorkingDirectory(dir);
  proc.start(gitExe, args);
  if (!proc.waitForFinished() || proc.exitCode() != 0)
    return false;
  if (out != nullptr)
    *out = QString::fromUtf8(proc.readAllStandardOutput());
  return true;
}

QString tst_util::setUpBackupRepo(const QString &dir, QString *gitExe) {
  *gitExe = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (gitExe->isEmpty())
    return QString();
  const QString tracked = QDir::cleanPath(dir + "/tracked.gpg");
  QFile f(tracked);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
    return QString();
  f.write("ciphertext v1\n");
  f.close();
  if (!runGit(*gitExe, dir, {"init", "-q"}) ||
      !runGit(*gitExe, dir, {"config", "user.name", "Test User"}) ||
      !runGit(*gitExe, dir, {"config", "user.email", "test@example.com"}) ||
      !runGit(*gitExe, dir, {"config", "commit.gpgsign", "false"}) ||
      !runGit(*gitExe, dir, {"add", "tracked.gpg"}) ||
      !runGit(*gitExe, dir, {"commit", "-q", "-m", "initial"}))
    return QString();
  return tracked;
}

/**
 * @brief As pass signs its own commits when git config pass.signcommits is
 * true, so does QtPass's git; without it, none is signed; and a commit that
 * cannot be signed fails rather than going in unsigned. A stand-in
 * gpg.program "signs", so no key is needed.
 */
void tst_util::commitsAreSignedWhenTheStoreAsks() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QString gitExe;
  const QString tracked = setUpBackupRepo(tmp.path(), &gitExe);
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  QVERIFY(!tracked.isEmpty());
  const QString signer = tmp.filePath(QStringLiteral("fake-gpg"));
  {
    QFile script(signer);
    QVERIFY(script.open(QIODevice::WriteOnly));
    // What git needs from gpg: a signature on stdout, SIG_CREATED in the
    // status output (fd 2 by git's --status-fd=2).
    script.write("#!/bin/sh\ncat >/dev/null\n"
                 "echo '[GNUPG:] SIG_CREATED D 1 8 00 1 X' >&2\n"
                 "printf -- '-----BEGIN PGP SIGNATURE-----\\n\\nfake\\n"
                 "-----END PGP SIGNATURE-----\\n'\n");
  }
  QVERIFY(QFile::setPermissions(signer, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  // Nothing of the user's own git config: a global gpg.format=ssh would
  // sign with their real key and never call gpg.program at all.
  const QByteArray oldGlobal = qgetenv("GIT_CONFIG_GLOBAL");
  const bool hadGlobal = qEnvironmentVariableIsSet("GIT_CONFIG_GLOBAL");
  const bool hadNoSystem = qEnvironmentVariableIsSet("GIT_CONFIG_NOSYSTEM");
  const QByteArray oldNoSystem = qgetenv("GIT_CONFIG_NOSYSTEM");
  qputenv("GIT_CONFIG_GLOBAL",
          QFile::encodeName(tmp.filePath(QStringLiteral("no-global-config"))));
  qputenv("GIT_CONFIG_NOSYSTEM", "1");
  const auto restore = qScopeGuard([&] {
    if (hadGlobal) {
      qputenv("GIT_CONFIG_GLOBAL", oldGlobal);
    } else {
      qunsetenv("GIT_CONFIG_GLOBAL");
    }
    if (hadNoSystem) {
      qputenv("GIT_CONFIG_NOSYSTEM", oldNoSystem);
    } else {
      qunsetenv("GIT_CONFIG_NOSYSTEM");
    }
  });
  QVERIFY(runGit(gitExe, tmp.path(), {"config", "gpg.format", "openpgp"}));
  QVERIFY(runGit(gitExe, tmp.path(), {"config", "gpg.program", signer}));
  const auto modify = [&tracked](const QByteArray &content) {
    QFile f(tracked);
    return f.open(QIODevice::WriteOnly) && f.write(content) > 0;
  };
  const auto headSigned = [&gitExe, &tmp] {
    QString commit;
    runGit(gitExe, tmp.path(), {"cat-file", "commit", "HEAD"}, &commit);
    return commit.contains(QStringLiteral("gpgsig"));
  };

  TestPass pass;
  AppSettings s;
  s.useGit = true;
  s.gitExecutable = gitExe;
  s.passStore = tmp.path();
  pass.init(s);

  QVERIFY(modify("v2\n"));
  QVERIFY(pass.callCreateBackupCommit());
  QVERIFY2(!headSigned(), "not asked for: not signed");

  QVERIFY(runGit(gitExe, tmp.path(), {"config", "pass.signcommits", "true"}));
  QVERIFY(modify("v3 changed\n"));
  QVERIFY(pass.callCreateBackupCommit());
  QVERIFY2(headSigned(), "pass.signcommits: signed, as pass signs");

  // The queued commit every insert, remove and move ends in signs too.
  QVERIFY(modify("v3 queued, longer\n"));
  QVERIFY(runGit(gitExe, tmp.path(), {"add", "tracked.gpg"}));
  QString beforeQueued;
  QVERIFY(runGit(gitExe, tmp.path(), {"rev-parse", "HEAD"}, &beforeQueued));
  pass.callGitCommit(tracked, QStringLiteral("Edit for tracked using QtPass."));
  QTRY_VERIFY_WITH_TIMEOUT(
      [&] {
        QString head;
        runGit(gitExe, tmp.path(), {"rev-parse", "HEAD"}, &head);
        return head != beforeQueued;
      }(),
      10000);
  QVERIFY2(headSigned(), "the queued commit: signed");

  // A signer that fails: the commit fails, it does not go in unsigned.
  {
    QFile script(signer);
    QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Truncate));
    script.write("#!/bin/sh\nexit 1\n");
  }
  QString before;
  QVERIFY(runGit(gitExe, tmp.path(), {"rev-parse", "HEAD"}, &before));
  QVERIFY(modify("v4 changed again\n"));
  QVERIFY(!pass.callCreateBackupCommit());
  QString after;
  QVERIFY(runGit(gitExe, tmp.path(), {"rev-parse", "HEAD"}, &after));
  QCOMPARE(after, before);
#endif
}

/**
 * @brief createBackupCommit snapshots modified tracked files but leaves
 * untracked ones (plaintext exports, swap files) out of the commit.
 *
 * Regression for #1682: `git add -A` staged everything in the store, so an
 * untracked plaintext file ended up in a commit that autoPush then sent to
 * the shared remote.
 */
void tst_util::createBackupCommitLeavesUntrackedFilesAlone() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QString gitExe;
  const QString tracked = setUpBackupRepo(tmp.path(), &gitExe);
  if (gitExe.isEmpty())
    QSKIP("git not installed - skipping createBackupCommit test");
  QVERIFY2(!tracked.isEmpty(), "git repo setup should succeed");

  // Modify the tracked file and drop an untracked plaintext file next to it.
  {
    QFile f(tracked);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("ciphertext v2\n");
  }
  {
    QFile f(QDir::cleanPath(tmp.path() + "/export.txt"));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("plaintext that must never be committed\n");
  }

  TestPass pass;
  AppSettings s;
  s.useGit = true;
  s.gitExecutable = gitExe;
  s.passStore = tmp.path();
  pass.init(s);
  QVERIFY2(pass.callCreateBackupCommit(), "backup commit should succeed");

  QString log;
  QVERIFY(runGit(gitExe, tmp.path(), {"log", "--format=%s"}, &log));
  const QStringList subjects = log.split('\n', Qt::SkipEmptyParts);
  QCOMPARE(subjects.size(), 2);
  QCOMPARE(subjects.first(), QStringLiteral("Backup before re-encryption"));

  QString lsFiles;
  QVERIFY(runGit(gitExe, tmp.path(), {"ls-files"}, &lsFiles));
  QVERIFY2(!lsFiles.contains(QStringLiteral("export.txt")),
           qPrintable(QStringLiteral("untracked file must not be committed, "
                                     "tracked files: %1")
                          .arg(lsFiles.trimmed())));

  QString status;
  QVERIFY(runGit(gitExe, tmp.path(), {"status", "--porcelain"}, &status));
  QVERIFY2(status.contains(QStringLiteral("?? export.txt")),
           qPrintable(QStringLiteral("untracked file must still be untracked, "
                                     "status: %1")
                          .arg(status.trimmed())));
  QVERIFY2(!status.contains(QStringLiteral("tracked.gpg")),
           qPrintable(QStringLiteral("tracked change must be committed, "
                                     "status: %1")
                          .arg(status.trimmed())));
}

/**
 * @brief Scan ANT-2026-K22L035R, the rest on main: a pull that stopped
 *        mid-checkout leaves the pulled versions of files in the work tree
 *        with HEAD where it was. pullBeforeReencrypt() catches that in its
 *        own run; the leftovers of an earlier pull (auto-pull off, or a
 *        later pull that went through after the writer reverted) went into
 *        the backup commit as the user's own, signed with their key. A
 *        change that is a version, or a removal, from the remote history
 *        is refused; an entry the user wrote is backed up as before.
 */
void tst_util::createBackupCommitRefusesWhatThePullLeft() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.filePath(QStringLiteral("store"));
  const QString remote = tmp.filePath(QStringLiteral("remote.git"));
  const QString other = tmp.filePath(QStringLiteral("other"));
  QVERIFY(QDir().mkpath(store));
  QString gitExe;
  const QString tracked = setUpBackupRepo(store, &gitExe);
  if (gitExe.isEmpty())
    QSKIP("git not installed - skipping createBackupCommit test");
  QVERIFY2(!tracked.isEmpty(), "git repo setup should succeed");
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  const QString gone = store + QStringLiteral("/gone.gpg");
  QVERIFY(write(gone, "to be removed\n"));
  QVERIFY(runGit(gitExe, store, {"add", "gone.gpg"}));
  QVERIFY(runGit(gitExe, store, {"commit", "-q", "-m", "gone"}));
  QVERIFY(runGit(gitExe, tmp.path(), {"init", "-q", "--bare", remote}));
  QVERIFY(runGit(gitExe, store, {"remote", "add", "origin", remote}));
  QVERIFY(runGit(gitExe, store, {"push", "-q", "-u", "origin", "HEAD"}));
  // Someone with push access changes one entry and removes the other.
  QVERIFY(runGit(gitExe, tmp.path(), {"clone", "-q", remote, other}));
  QVERIFY(runGit(gitExe, other, {"config", "user.name", "Writer"}));
  QVERIFY(runGit(gitExe, other, {"config", "user.email", "w@example.org"}));
  QVERIFY(runGit(gitExe, other, {"config", "commit.gpgsign", "false"}));
  QVERIFY(write(other + QStringLiteral("/tracked.gpg"), "planted\n"));
  QVERIFY(runGit(gitExe, other, {"rm", "-q", "gone.gpg"}));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-am", "planted"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(runGit(gitExe, store, {"fetch", "-q"}));

  TestPass pass;
  AppSettings s;
  s.useGit = true;
  s.gitExecutable = gitExe;
  s.passStore = store;
  pass.init(s);
  QSignalSpy critical(&pass, &Pass::critical);
  QString head;
  QVERIFY(runGit(gitExe, store, {"rev-parse", "HEAD"}, &head));
  const auto refusedUnchanged = [&]() {
    QString now;
    return !pass.callCreateBackupCommit() && !critical.isEmpty() &&
           critical.last().at(1).toString().contains(
               QStringLiteral("pulled commits")) &&
           runGit(gitExe, store, {"rev-parse", "HEAD"}, &now) && now == head;
  };

  // A checkout that stopped part way: the pulled version, HEAD as it was.
  QVERIFY(write(tracked, "planted\n"));
  QVERIFY(refusedUnchanged());
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "tracked.gpg"}));
  // A removal the pull made.
  QVERIFY(QFile::remove(gone));
  QVERIFY(refusedUnchanged());
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "gone.gpg"}));

  // The writer reverts and the next pull goes through around the
  // leftover: still the remote's version, not the user's.
  QVERIFY(runGit(gitExe, other, {"revert", "--no-edit", "HEAD"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(write(tracked, "planted\n"));
  QVERIFY(runGit(gitExe, store, {"pull", "-q", "--ff-only"}));
  QVERIFY(runGit(gitExe, store, {"rev-parse", "HEAD"}, &head));
  QVERIFY(refusedUnchanged());
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "tracked.gpg"}));

  // An entry the remote removed once and has again since, in other bytes:
  // removing it now is the user's doing, backed up.
  QVERIFY(write(other + QStringLiteral("/gone.gpg"), "back again\n"));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-am", "back"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(runGit(gitExe, store, {"pull", "-q", "--ff-only"}));
  QVERIFY(QFile::remove(gone));
  {
    const int before = critical.count();
    QVERIFY(pass.callCreateBackupCommit());
    QCOMPARE(critical.count(), before);
  }
  QVERIFY(runGit(gitExe, store, {"reset", "-q", "--hard", "HEAD~1"}));
  QVERIFY(runGit(gitExe, store, {"rev-parse", "HEAD"}, &head));

  // A merge that keeps this side's version still brought the other's.
  QVERIFY(runGit(gitExe, other, {"checkout", "-q", "-b", "side"}));
  QVERIFY(write(other + QStringLiteral("/tracked.gpg"), "merged in\n"));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-am", "side"}));
  QVERIFY(runGit(gitExe, other, {"checkout", "-q", "-"}));
  QVERIFY(runGit(gitExe, other,
                 {"merge", "-q", "-s", "ours", "--no-edit", "side"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(runGit(gitExe, store, {"pull", "-q", "--ff-only"}));
  QVERIFY(runGit(gitExe, store, {"rev-parse", "HEAD"}, &head));
  QVERIFY(write(tracked, "merged in\n"));
  QVERIFY(refusedUnchanged());
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "tracked.gpg"}));

  // A version the remote had until a force-push took it out again.
  QVERIFY(write(other + QStringLiteral("/tracked.gpg"), "forced out\n"));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-am", "forced"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(runGit(gitExe, store, {"fetch", "-q"}));
  QVERIFY(runGit(gitExe, other, {"reset", "-q", "--hard", "HEAD~1"}));
  QVERIFY(write(other + QStringLiteral("/more.gpg"), "more\n"));
  QVERIFY(runGit(gitExe, other, {"add", "more.gpg"}));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-m", "more"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q", "-f"}));
  QVERIFY(write(tracked, "forced out\n"));
  QVERIFY(runGit(gitExe, store, {"pull", "-q", "--ff-only"}));
  QVERIFY(runGit(gitExe, store, {"rev-parse", "HEAD"}, &head));
  QVERIFY(refusedUnchanged());
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "tracked.gpg"}));

#ifndef Q_OS_WIN
  // A link the pull made: what `add -u` records is its text.
  QVERIFY(QFile::remove(other + QStringLiteral("/tracked.gpg")));
  QVERIFY(QFile::link(QStringLiteral("more.gpg"),
                      other + QStringLiteral("/tracked.gpg")));
  QVERIFY(runGit(gitExe, other, {"commit", "-q", "-am", "link"}));
  QVERIFY(runGit(gitExe, other, {"push", "-q"}));
  QVERIFY(runGit(gitExe, store, {"fetch", "-q"}));
  QVERIFY(QFile::remove(tracked));
  QVERIFY(QFile::link(QStringLiteral("more.gpg"), tracked));
  QVERIFY(refusedUnchanged());
  QVERIFY(QFile::remove(tracked));
  QVERIFY(runGit(gitExe, store, {"checkout", "--", "tracked.gpg"}));
#endif
  const int refusals = critical.count();

  // An entry the user wrote is backed up, as before.
  QVERIFY(write(tracked, "the user's own\n"));
  QVERIFY(pass.callCreateBackupCommit());
  QCOMPARE(critical.count(), refusals);
  QString subject;
  QVERIFY(runGit(gitExe, store, {"log", "-1", "--format=%s"}, &subject));
  QCOMPARE(subject.trimmed(), QStringLiteral("Backup before re-encryption"));

  // A repository with no commit yet: its staged entries are backed up as
  // before, the first commit.
  const QString fresh = tmp.filePath(QStringLiteral("fresh"));
  QVERIFY(QDir().mkpath(fresh));
  QVERIFY(runGit(gitExe, fresh, {"init", "-q"}));
  QVERIFY(runGit(gitExe, fresh, {"config", "user.name", "Test User"}));
  QVERIFY(runGit(gitExe, fresh, {"config", "user.email", "t@example.com"}));
  QVERIFY(runGit(gitExe, fresh, {"config", "commit.gpgsign", "false"}));
  QVERIFY(write(fresh + QStringLiteral("/first.gpg"), "first\n"));
  QVERIFY(runGit(gitExe, fresh, {"add", "first.gpg"}));
  QVERIFY(write(fresh + QStringLiteral("/first.gpg"), "first, edited\n"));
  TestPass freshPass;
  AppSettings f = s;
  f.passStore = fresh;
  freshPass.init(f);
  QVERIFY(freshPass.callCreateBackupCommit());
  QVERIFY(runGit(gitExe, fresh, {"log", "-1", "--format=%s"}, &subject));
  QCOMPARE(subject.trimmed(), QStringLiteral("Backup before re-encryption"));
}

/**
 * @brief With a clean tracked tree, an untracked file alone must not trigger
 * a backup commit at all.
 */
void tst_util::createBackupCommitSkipsWhenOnlyUntrackedFiles() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QString gitExe;
  const QString tracked = setUpBackupRepo(tmp.path(), &gitExe);
  if (gitExe.isEmpty())
    QSKIP("git not installed - skipping createBackupCommit test");
  QVERIFY2(!tracked.isEmpty(), "git repo setup should succeed");

  {
    QFile f(QDir::cleanPath(tmp.path() + "/.tracked.gpg.swp"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("swap");
  }

  TestPass pass;
  AppSettings s;
  s.useGit = true;
  s.gitExecutable = gitExe;
  s.passStore = tmp.path();
  pass.init(s);
  QVERIFY2(pass.callCreateBackupCommit(),
           "a clean tracked tree is a successful no-op");

  QString log;
  QVERIFY(runGit(gitExe, tmp.path(), {"log", "--format=%s"}, &log));
  QCOMPARE(log.split('\n', Qt::SkipEmptyParts),
           QStringList{QStringLiteral("initial")});

  QString lsFiles;
  QVERIFY(runGit(gitExe, tmp.path(), {"ls-files"}, &lsFiles));
  QCOMPARE(lsFiles.trimmed(), QStringLiteral("tracked.gpg"));
}

/**
 * @brief Init stages a folder .gpg-id that exists on disk but that git does
 * not track yet.
 *
 * MainWindow::addFolder writes the new folder's .gpg-id without staging it,
 * and since #1685 the backup commit before re-encryption only picks up
 * tracked files. Init used to decide whether to `git add` from
 * QFileInfo::exists, so for such a file it skipped the add and its
 * `git commit -- <file>` failed on the untracked pathspec, leaving the
 * re-encrypted entries to be pushed without the recipients file.
 *
 * The add/commit also used to run on the asynchronous executor while
 * reencryptPath issued blocking git calls, so the two raced for the index
 * lock; Init is sequential now, which is why this test can expect exactly
 * one finishedInit and the "Added" commit on top.
 */
void tst_util::initStagesUntrackedGpgId() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QString gitExe;
  const QString tracked = setUpBackupRepo(tmp.path(), &gitExe);
  if (gitExe.isEmpty())
    QSKIP("git not installed - skipping Init test");
  QVERIFY2(!tracked.isEmpty(), "git repo setup should succeed");

  // Mimic addFolder: the folder and its .gpg-id exist, git knows neither.
  const QString folder = QDir::cleanPath(tmp.path() + "/work") + "/";
  QVERIFY(QDir().mkpath(folder));
  {
    QFile f(folder + ".gpg-id");
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("inheritedkey123\n");
  }

  TestPass pass;
  AppSettings s;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = false;
  s.autoPush = false;
  s.passSigningKey.clear();
  s.gitExecutable = gitExe;
  s.passStore = tmp.path();
  pass.init(s);

  UserInfo user;
  user.key_id = QStringLiteral("testkey123");
  user.enabled = true;
  user.have_secret = true;

  QSignalSpy doneSpy(&pass, &Pass::finishedInit);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  pass.Init(folder, {user});
  QVERIFY2(
      errSpy.isEmpty(),
      qPrintable(QStringLiteral("git add/commit of the .gpg-id failed: %1")
                     .arg(errSpy.isEmpty() ? QString()
                                           : errSpy.first().at(1).toString())));
  QCOMPARE(doneSpy.count(), 1);

  QString lsFiles;
  QVERIFY(runGit(gitExe, tmp.path(), {"ls-files"}, &lsFiles));
  QVERIFY2(lsFiles.split('\n', Qt::SkipEmptyParts)
               .contains(QStringLiteral("work/.gpg-id")),
           qPrintable(QStringLiteral("work/.gpg-id must be tracked, got: %1")
                          .arg(lsFiles.trimmed())));

  QString log;
  QVERIFY(runGit(gitExe, tmp.path(), {"log", "--format=%s"}, &log));
  const QStringList subjects = log.split('\n', Qt::SkipEmptyParts);
  QCOMPARE(subjects.size(), 2);
  QCOMPARE(subjects.last(), QStringLiteral("initial"));
  // Relative to the store: the local path would be pushed with the commit.
  QCOMPARE(subjects.first(),
           QStringLiteral("Added work/.gpg-id using QtPass."));

  QString committed;
  QVERIFY(runGit(gitExe, tmp.path(),
                 {"show", "--pretty=format:", "--name-only", "HEAD"},
                 &committed));
  QVERIFY2(committed.split('\n', Qt::SkipEmptyParts)
               .contains(QStringLiteral("work/.gpg-id")),
           qPrintable(QStringLiteral("HEAD (%1) must contain work/.gpg-id, "
                                     "got: %2")
                          .arg(subjects.first(), committed.trimmed())));

  QString status;
  QVERIFY(runGit(gitExe, tmp.path(), {"status", "--porcelain"}, &status));
  QVERIFY2(status.trimmed().isEmpty(),
           qPrintable(QStringLiteral("store must be clean, status: %1")
                          .arg(status.trimmed())));

  QFile written(folder + ".gpg-id");
  QVERIFY(written.open(QIODevice::ReadOnly | QIODevice::Text));
  QCOMPARE(QString::fromUtf8(written.readAll()),
           QStringLiteral("testkey123\n"));
}

/**
 * @brief The "qtpass" category is compiled into release builds and only
 *        speaks when QT_LOGGING_RULES turns it on, so users can produce a
 *        trace without a debug build.
 */
void tst_util::loggingCategoryIsQuietUntilAsked() {
  QCOMPARE(QString::fromLatin1(lcQtPass().categoryName()),
           QStringLiteral("qtpass"));
  if (qEnvironmentVariableIsEmpty("QT_LOGGING_RULES")) {
    QVERIFY2(!lcQtPass().isDebugEnabled(),
             "debug output must be off by default");
  }
  QLoggingCategory::setFilterRules(QStringLiteral("qtpass.debug=true"));
  QVERIFY(lcQtPass().isDebugEnabled());
  QTest::ignoreMessage(QtDebugMsg,
                       QRegularExpression(QStringLiteral("trace me")));
  qCDebug(lcQtPass) << "trace me";
  QLoggingCategory::setFilterRules(QStringLiteral("qtpass.debug=false"));
  QVERIFY(!lcQtPass().isDebugEnabled());
}

/**
 * @brief The walker lists matching regular files at every depth and nothing
 *        else: a directory whose own name matches is entered, not listed; a
 *        hidden directory (.git, .stversions) is not entered at all; a hidden
 *        file is listed only when asked for. Asked for hidden folders too,
 *        it enters every one but .git and .extensions, as `pass init` does
 *        (ANT-2026-4DLI3Z4U).
 */
void tst_util::regularFilesUnderWalksRealDirectoriesOnly() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("sub/deeper")));
  QVERIFY(root.mkpath(QStringLiteral(".git/objects")));
  QVERIFY(root.mkpath(QStringLiteral(".extensions")));
  QVERIFY(root.mkpath(QStringLiteral(".stversions/team")));
  QVERIFY(root.mkpath(QStringLiteral("sub/.aws")));
  QVERIFY(root.mkpath(QStringLiteral("folder.gpg")));
  QVERIFY(root.mkpath(QStringLiteral("attr")));
  const QStringList wanted{
      root.filePath(QStringLiteral("top.gpg")),
      root.filePath(QStringLiteral("sub/mid.gpg")),
      root.filePath(QStringLiteral("sub/deeper/low.gpg")),
      root.filePath(QStringLiteral("folder.gpg/inside.gpg")),
  };
  const QStringList unwanted{
      root.filePath(QStringLiteral("notes.txt")),
      root.filePath(QStringLiteral("sub/.gpg-id")),
      root.filePath(QStringLiteral(".git/objects/stash.gpg")),
      root.filePath(QStringLiteral(".git/.gpg-id")),
      root.filePath(QStringLiteral(".extensions/ext.gpg")),
      root.filePath(QStringLiteral(".stversions/team/old.gpg")),
      root.filePath(QStringLiteral("sub/.aws/credentials.gpg")),
      root.filePath(QStringLiteral("sub/.dotfile.gpg")),
      root.filePath(QStringLiteral("attr/inside.gpg")),
  };
  for (const QString &path : wanted + unwanted) {
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly), qPrintable(path));
    f.write("x");
  }
  // A dot name is hidden everywhere (the convention, applied by QtPass
  // itself since Qt's isHidden() does not on every platform); "attr" is
  // hidden by attribute where there is one, and a plain folder elsewhere.
#ifdef Q_OS_WIN
  QVERIFY(SetFileAttributesW(
      reinterpret_cast<LPCWSTR>(
          QDir::toNativeSeparators(root.filePath(QStringLiteral("attr")))
              .utf16()),
      FILE_ATTRIBUTE_HIDDEN));
  const QStringList attrHidden;
#else
  const QStringList attrHidden{
      root.filePath(QStringLiteral("attr/inside.gpg"))};
#endif
  QStringList skipped;
  const QStringList found = Util::regularFilesUnder(
      storeDir.path(), QStringList() << QStringLiteral("*.gpg"), &skipped);
  // A directory's files first, then its subdirectories by name: the order
  // the native search shows its results in.
  const QStringList expectedOrder =
      QStringList{root.filePath(QStringLiteral("top.gpg"))} + attrHidden +
      QStringList{root.filePath(QStringLiteral("folder.gpg/inside.gpg")),
                  root.filePath(QStringLiteral("sub/mid.gpg")),
                  root.filePath(QStringLiteral("sub/deeper/low.gpg"))};
  QCOMPARE(found, expectedOrder);
  QVERIFY(skipped.isEmpty());
  // Hidden files on request, hidden directories never.
  QStringList withHidden = Util::regularFilesUnder(
      storeDir.path(), {QStringLiteral("*.gpg"), QStringLiteral(".gpg-id")},
      nullptr, Util::HiddenEntries::Files);
  withHidden.sort();
  QStringList expectedWithHidden =
      wanted + attrHidden +
      QStringList{root.filePath(QStringLiteral("sub/.gpg-id")),
                  root.filePath(QStringLiteral("sub/.dotfile.gpg"))};
  expectedWithHidden.sort();
  QCOMPARE(withHidden, expectedWithHidden);
  // Hidden folders too: all but .git and .extensions, as pass walks them.
  QStringList withFolders = Util::regularFilesUnder(
      storeDir.path(), {QStringLiteral("*.gpg"), QStringLiteral(".gpg-id")},
      nullptr, Util::HiddenEntries::FilesAndFolders);
  withFolders.sort();
  QStringList expectedWithFolders =
      wanted +
      QStringList{root.filePath(QStringLiteral("attr/inside.gpg")),
                  root.filePath(QStringLiteral("sub/.gpg-id")),
                  root.filePath(QStringLiteral("sub/.dotfile.gpg")),
                  root.filePath(QStringLiteral(".stversions/team/old.gpg")),
                  root.filePath(QStringLiteral("sub/.aws/credentials.gpg"))};
  expectedWithFolders.sort();
  QCOMPARE(withFolders, expectedWithFolders);
  QCOMPARE(Util::regularFilesUnder(storeDir.path(), {QStringLiteral("*.txt")}),
           QStringList{root.filePath(QStringLiteral("notes.txt"))});
  // A relative root still yields absolute paths.
  const QString cwd = QDir::currentPath();
  const auto restoreCwd = qScopeGuard([&cwd] { QDir::setCurrent(cwd); });
  QVERIFY(QDir::setCurrent(storeDir.path()));
  // Against currentPath(): on macOS the temp dir is reached through the
  // /var -> /private/var link and the cwd is the resolved form.
  const QDir here(QDir::currentPath());
  QCOMPARE(
      Util::regularFilesUnder(QStringLiteral("."), {QStringLiteral("*.txt")}),
      QStringList{here.filePath(QStringLiteral("notes.txt"))});
  QCOMPARE(Util::directoriesUnder(QStringLiteral("sub")),
           QStringList{here.filePath(QStringLiteral("sub/deeper"))});
}

/**
 * @brief A symlink is neither listed nor entered, whether it points at a
 *        file or a directory. Every linked directory and every linked file
 *        whose name matches is reported as skipped; a linked file under
 *        another name is nobody's business.
 */
void tst_util::regularFilesUnderLeavesSymlinksOut() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  for (const QString &path : {root.filePath(QStringLiteral("real.gpg")),
                              outside.filePath(QStringLiteral("secret.gpg"))}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("secret.gpg")),
                      root.filePath(QStringLiteral("file-link.gpg"))));
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("dir-link"))));
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("dir-link.gpg"))));
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("secret.gpg")),
                      root.filePath(QStringLiteral("notes.txt"))));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("nowhere")),
                      root.filePath(QStringLiteral("dangling.gpg"))));
  QStringList skipped;
  const QStringList found = Util::regularFilesUnder(
      storeDir.path(), QStringList() << QStringLiteral("*.gpg"), &skipped);
  QCOMPARE(found, QStringList{root.filePath(QStringLiteral("real.gpg"))});
  skipped.sort();
  QCOMPARE(skipped,
           (QStringList{root.filePath(QStringLiteral("dangling.gpg")),
                        root.filePath(QStringLiteral("dir-link")),
                        root.filePath(QStringLiteral("dir-link.gpg")),
                        root.filePath(QStringLiteral("file-link.gpg"))}));
#endif
}

/**
 * @brief An NTFS junction is a directory reparse point that Qt does not
 *        report as a symlink (QDir::NoSymLinks lets it through and
 *        QDirIterator recurses into it), so the walker has to refuse it
 *        itself: nothing behind a junction may be listed, and every junction
 *        is reported as skipped.
 */
void tst_util::regularFilesUnderLeavesJunctionsOut() {
#ifndef Q_OS_WIN
  QSKIP("junctions exist on NTFS only");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  for (const QString &path : {root.filePath(QStringLiteral("real.gpg")),
                              outside.filePath(QStringLiteral("secret.gpg"))}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  // mklink /J needs no privilege, unlike mklink /D.
  const auto junction = [&](const QString &name) {
    const QString link = QDir::toNativeSeparators(root.filePath(name));
    const QString target = QDir::toNativeSeparators(outsideDir.path());
    QProcess cmd;
    cmd.start(QStringLiteral("cmd.exe"),
              {QStringLiteral("/c"), QStringLiteral("mklink"),
               QStringLiteral("/J"), link, target});
    return cmd.waitForFinished(10000) && cmd.exitCode() == 0 &&
           QFileInfo(root.filePath(name)).isJunction();
  };
  if (!junction(QStringLiteral("dir-junction"))) {
    // CI must not lose this test quietly.
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
  QVERIFY(junction(QStringLiteral("dir-junction.gpg")));
  // The precondition this test guards against: Qt sees a plain directory.
  QVERIFY(
      !QFileInfo(root.filePath(QStringLiteral("dir-junction"))).isSymLink());
  QStringList skipped;
  const QStringList found = Util::regularFilesUnder(
      storeDir.path(), QStringList() << QStringLiteral("*.gpg"), &skipped);
  QCOMPARE(found, QStringList{root.filePath(QStringLiteral("real.gpg"))});
  skipped.sort();
  QCOMPARE(skipped,
           (QStringList{root.filePath(QStringLiteral("dir-junction")),
                        root.filePath(QStringLiteral("dir-junction.gpg"))}));
  // Removing a junction must not touch what it points at.
  QVERIFY(QDir().rmdir(root.filePath(QStringLiteral("dir-junction"))));
  QVERIFY(QDir().rmdir(root.filePath(QStringLiteral("dir-junction.gpg"))));
  QVERIFY(QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))));
#endif
}

/**
 * @brief A file swapped in under the temporary's name before the rename is
 *        reported, not taken for what was written. The temporary is kept
 *        open until the check: closed and unlinked, its inode number is
 *        free, ext4 hands it to the next file made, and the swapped-in file
 *        passed (the dialog reported "saved" with another account's file).
 */
void tst_util::stagedWriteCatchesAFileSwappedUnderTheTemporary() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString entry = QDir(tmp.path()).filePath(QStringLiteral("bank.gpg"));
  const auto unhook = qScopeGuard([] { Util::setBeforePlacingForTests({}); });
  Util::setBeforePlacingForTests([](const QString &temporary) {
    // A co-writer replaces the temporary: unlink, then a file of its own.
    QFile::remove(temporary);
    QFile other(temporary);
    if (other.open(QIODevice::WriteOnly)) {
      other.write("someone else's");
    }
  });
  QString why;
  QVERIFY(
      !Util::writeFileReplacing(entry, QByteArrayLiteral("mine"), false, &why));
  QVERIFY2(why.contains(QStringLiteral("swapped")), qPrintable(why));

  // Untouched, the write stands.
  Util::setBeforePlacingForTests({});
  QVERIFY(
      Util::writeFileReplacing(entry, QByteArrayLiteral("mine"), true, &why));
  QFile written(entry);
  QVERIFY(written.open(QIODevice::ReadOnly));
  QCOMPARE(written.readAll(), QByteArrayLiteral("mine"));
}

/**
 * @brief A folder the walk cannot read is reported, not taken for an empty
 *        one: re-encryption left its entries encrypted to a removed key and
 *        reported success. A readable empty folder is not reported.
 */
void tst_util::regularFilesUnderReportsFoldersItCannotRead() {
#ifdef Q_OS_WIN
  QSKIP("relies on Unix directory permissions");
#else
  if (::geteuid() == 0)
    QSKIP("root reads anywhere");
  // Search but no read: the listing fails. Read but no search: the names
  // come, but nothing in the folder can be looked at.
  const QFile::Permissions noRead = QFile::WriteOwner | QFile::ExeOwner;
  const QFile::Permissions noSearch = QFile::ReadOwner | QFile::WriteOwner;
  for (const QFile::Permissions mode : {noRead, noSearch}) {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QDir store(tmp.path());
    QVERIFY(store.mkpath(QStringLiteral("finance/sub")));
    QVERIFY(store.mkpath(QStringLiteral("empty")));
    for (const QString &name :
         {QStringLiteral("mail.gpg"), QStringLiteral("finance/bank.gpg"),
          QStringLiteral("finance/sub/card.gpg")}) {
      QFile f(store.filePath(name));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("x");
    }
    const QString finance = store.filePath(QStringLiteral("finance"));
    QVERIFY(QFile::setPermissions(finance, mode));
    const auto restore = qScopeGuard([&finance] {
      QFile::setPermissions(finance, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner);
    });
    QStringList skipped;
    QStringList unlisted;
    const QStringList files =
        Util::regularFilesUnder(tmp.path(), {QStringLiteral("*.gpg")}, &skipped,
                                Util::HiddenEntries::Skip, &unlisted);
    QCOMPARE(files, QStringList{store.filePath(QStringLiteral("mail.gpg"))});
    QCOMPARE(unlisted, QStringList{finance});
    QVERIFY2(skipped.isEmpty(), qPrintable(skipped.join(' ')));
    // Without the out-parameter the walk is as it was for other callers.
    QVERIFY(Util::regularFilesUnder(tmp.path(), {QStringLiteral("*.gpg")})
                .contains(store.filePath(QStringLiteral("mail.gpg"))));
  }
#endif
}

/**
 * @brief A folder holding a name that is not valid UTF-8 is reported as
 *        unlisted: Qt leaves such a name out of the listing, so the walk
 *        would miss it without a sign while pass, find and git still see it.
 */
void tst_util::regularFilesUnderReportsFoldersWithUnreadableNames() {
#ifdef Q_OS_WIN
  QSKIP("Windows file names are UTF-16 and always readable");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QDir store(tmp.path());
  QVERIFY(store.mkpath(QStringLiteral("team/sub")));
  QVERIFY(store.mkpath(QStringLiteral("other")));
  const QString mail = store.filePath(QStringLiteral("mail.gpg"));
  for (const QString &name :
       {mail, store.filePath(QStringLiteral("team/a.gpg")),
        store.filePath(QStringLiteral("team/sub/b.gpg")),
        store.filePath(QStringLiteral("other/c.gpg"))}) {
    QFile f(name);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString team = store.filePath(QStringLiteral("team"));
  const QString other = store.filePath(QStringLiteral("other"));
  QVERIFY(!Util::hasUnreadableName(team));
  // A folder and a file named in Latin-1, as an old tool or another system
  // may have left them.
  const QByteArray badFolder = QFile::encodeName(team) + "/old\xff";
  const QByteArray badFile = QFile::encodeName(other) + "/old\xe9.gpg";
  if (::mkdir(badFolder.constData(), 0700) != 0) {
    QSKIP("this file system refuses names that are not UTF-8");
  }
  const auto cleanup = qScopeGuard([&badFolder, &badFile] {
    ::rmdir(badFolder.constData());
    ::unlink(badFile.constData());
  });
  const int fd = ::open(badFile.constData(), O_CREAT | O_WRONLY, 0600);
  QVERIFY(fd >= 0);
  ::close(fd);

  QVERIFY(Util::hasUnreadableName(team));
  QVERIFY(Util::hasUnreadableName(other));
  QVERIFY(!Util::hasUnreadableName(store.path()));
  QVERIFY(!Util::hasUnreadableName(store.filePath(QStringLiteral("team/sub"))));
  QStringList skipped;
  QStringList unlisted;
  const QStringList files =
      Util::regularFilesUnder(tmp.path(), {QStringLiteral("*.gpg")}, &skipped,
                              Util::HiddenEntries::Skip, &unlisted);
  QCOMPARE(files, QStringList{mail});
  QCOMPARE(unlisted, (QStringList{other, team}));
#endif
}

/**
 * @brief A FIFO, socket or device is not a regular file: never listed, and
 *        reported as skipped when it sits under a name the caller wants, so
 *        the recovery pass can refuse to treat it as a backup.
 */
void tst_util::regularFilesUnderReportsSpecialFilesUnderAWantedName() {
#ifdef Q_OS_WIN
  QSKIP("no mkfifo on Windows");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  {
    QFile f(root.filePath(QStringLiteral("real.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString fifo = root.filePath(QStringLiteral("odd.gpg"));
  const QString ignoredFifo = root.filePath(QStringLiteral("odd.txt"));
  QCOMPARE(mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  QCOMPARE(mkfifo(QFile::encodeName(ignoredFifo).constData(), 0600), 0);
  QStringList skipped;
  const QStringList found = Util::regularFilesUnder(
      storeDir.path(), QStringList() << QStringLiteral("*.gpg"), &skipped);
  QCOMPARE(found, QStringList{root.filePath(QStringLiteral("real.gpg"))});
  QCOMPARE(skipped, QStringList{fifo});
#endif
}

/**
 * @brief Scan ANT-2026-A2HE9KJT: the new-entry folder list stops walking at
 *        its folder and character limits, and always holds the folder the
 *        entry is added in, so it never falls back to another folder with
 *        other recipients.
 */
void tst_util::newEntryFoldersStopAtTheirLimits() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("a/b/c/d")));
  QVERIFY(root.mkpath(QStringLiteral("x")));
  QVERIFY(root.mkpath(QStringLiteral("y")));
  QVERIFY(root.mkpath(QStringLiteral(".git/objects")));

  const QString all = QStringLiteral(".");
  QCOMPARE(Util::newEntryFolders(storeDir.path(), all, 100, 1000),
           (QStringList{QString(), QStringLiteral("a"), QStringLiteral("a/b"),
                        QStringLiteral("a/b/c"), QStringLiteral("a/b/c/d"),
                        QStringLiteral("x"), QStringLiteral("y")}));
  // Two folders: the walk lists a folder's subfolders by name, then
  // enters them, and goes no further.
  QCOMPARE(Util::newEntryFolders(storeDir.path(), all, 2, 1000),
           (QStringList{QString(), QStringLiteral("a"), QStringLiteral("x")}));
  // Seven characters of path: "a", "x", "y" and "a/b" are 6, "a/b/c"
  // would be 11.
  QCOMPARE(Util::newEntryFolders(storeDir.path(), all, 100, 7),
           (QStringList{QString(), QStringLiteral("a"), QStringLiteral("a/b"),
                        QStringLiteral("x"), QStringLiteral("y")}));
  // The current folder is there when the walk stopped before it.
  QCOMPARE(Util::newEntryFolders(storeDir.path(), QStringLiteral("y"), 2, 1000),
           (QStringList{QString(), QStringLiteral("a"), QStringLiteral("x"),
                        QStringLiteral("y")}));
  QCOMPARE(
      Util::newEntryFolders(storeDir.path(), QStringLiteral("a/b/c/d"), 1,
                            1000),
      (QStringList{QString(), QStringLiteral("a"), QStringLiteral("a/b/c/d")}));
  // But not one the walk would have kept out: a hidden folder, one that
  // is not there, or (where links can be made) a linked one.
  QCOMPARE(
      Util::newEntryFolders(storeDir.path(), QStringLiteral(".git"), 1, 1000),
      (QStringList{QString(), QStringLiteral("a")}));
  QCOMPARE(
      Util::newEntryFolders(storeDir.path(), QStringLiteral("nope"), 1, 1000),
      (QStringList{QString(), QStringLiteral("a")}));
#ifndef Q_OS_WIN
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("inner")));
  QVERIFY(
      QFile::link(outsideDir.path(), root.filePath(QStringLiteral("shared"))));
  QCOMPARE(
      Util::newEntryFolders(storeDir.path(), QStringLiteral("shared"), 1, 1000),
      (QStringList{QString(), QStringLiteral("a")}));
  QCOMPARE(Util::newEntryFolders(storeDir.path(),
                                 QStringLiteral("shared/inner"), 1, 1000),
           (QStringList{QString(), QStringLiteral("a")}));

  // A name that starts with ':' is a folder of the store, not a Qt
  // resource (no ':' in names on Windows). Made by an absolute path:
  // QDir takes ":team" for a resource and would make it elsewhere. The
  // walk stops at ":team"; ":team/inner" is added as the current folder.
  QVERIFY(QDir().mkpath(
      Util::joinPath(storeDir.path(), QStringLiteral(":team/inner"))));
  const QStringList colon = Util::newEntryFolders(
      storeDir.path(), QStringLiteral(":team/inner"), 1, 1000);
  QVERIFY2(colon.contains(QStringLiteral(":team/inner")),
           qPrintable(colon.join(QLatin1Char(','))));
#endif
}

/**
 * @brief directoriesUnder lists real, visible folders parents first; a
 *        hidden folder and a linked one are neither listed nor entered.
 */
void tst_util::directoriesUnderListsRealVisibleFoldersOnly() {
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("work/mail")));
  QVERIFY(root.mkpath(QStringLiteral("bank")));
  QVERIFY(root.mkpath(QStringLiteral(".git/objects")));
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("elsewhere")));
#ifdef Q_OS_WIN
  QVERIFY(SetFileAttributesW(
      reinterpret_cast<LPCWSTR>(
          QDir::toNativeSeparators(root.filePath(QStringLiteral(".git")))
              .utf16()),
      FILE_ATTRIBUTE_HIDDEN));
#else
  QVERIFY(
      QFile::link(outsideDir.path(), root.filePath(QStringLiteral("shared"))));
#endif
  QCOMPARE(Util::directoriesUnder(storeDir.path()),
           (QStringList{root.filePath(QStringLiteral("bank")),
                        root.filePath(QStringLiteral("work")),
                        root.filePath(QStringLiteral("work/mail"))}));
  // Hidden ones on request, Git's own never.
  QVERIFY(root.mkpath(QStringLiteral("work/.old/empty")));
  QStringList all = Util::directoriesUnder(
      storeDir.path(), Util::HiddenEntries::FilesAndFolders);
  all.sort();
  QCOMPARE(all, (QStringList{root.filePath(QStringLiteral("bank")),
                             root.filePath(QStringLiteral("work")),
                             root.filePath(QStringLiteral("work/.old")),
                             root.filePath(QStringLiteral("work/.old/empty")),
                             root.filePath(QStringLiteral("work/mail"))}));
}

/**
 * @brief isLinkedFolder answers for the entry named, not for what it points
 *        to, whether or not the path ends in a separator; a real folder, a
 *        file and a missing path are not links. The walkers, by contrast,
 *        follow a root that is a link: the configured store commonly is one.
 */
void tst_util::isLinkedFolderSeesThroughATrailingSeparator() {
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("real")));
  {
    QFile f(QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QVERIFY(!Util::isLinkedFolder(root.filePath(QStringLiteral("real"))));
  QVERIFY(!Util::isLinkedFolder(root.filePath(QStringLiteral("real/"))));
  QVERIFY(!Util::isLinkedFolder(root.filePath(QStringLiteral("missing/"))));
  QVERIFY(!Util::isLinkedFolder(storeDir.path() + QLatin1Char('/')));
  const QString link = root.filePath(QStringLiteral("shared"));
#ifdef Q_OS_WIN
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QStringLiteral("/J"), QDir::toNativeSeparators(link),
             QDir::toNativeSeparators(outsideDir.path())});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0) {
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
#else
  QVERIFY(QFile::link(outsideDir.path(), link));
#endif
  QVERIFY(Util::isLinkedFolder(link));
  QVERIFY(Util::isLinkedFolder(link + QLatin1Char('/')));
  // A linked root is walked on purpose (see the header); the caller decides.
  QCOMPARE(Util::regularFilesUnder(link, {QStringLiteral("*.gpg")}),
           QStringList{QDir(link).filePath(QStringLiteral("secret.gpg"))});
#ifdef Q_OS_WIN
  QVERIFY(QDir().rmdir(link));
#endif
}

/**
 * @brief A child of a linked folder is behind the link as much as the link
 *        is; a real folder is not, and the store root is never judged.
 */
void tst_util::isUnderLinkChecksEveryFolderOnTheWay() {
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("real/sub")));
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("sub")));
  const QString link = root.filePath(QStringLiteral("shared"));
#ifdef Q_OS_WIN
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QStringLiteral("/J"), QDir::toNativeSeparators(link),
             QDir::toNativeSeparators(outsideDir.path())});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0) {
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
#else
  QVERIFY(QFile::link(outsideDir.path(), link));
#endif
  const QString store = storeDir.path() + QLatin1Char('/');
  QVERIFY(Util::isUnderLink(link, store));
  QVERIFY(Util::isUnderLink(link + QLatin1Char('/'), store));
  QVERIFY(Util::isUnderLink(link + QStringLiteral("/sub/"), store));
  QVERIFY(Util::isUnderLink(link + QStringLiteral("/sub/entry.gpg"), store));
  // Without the leaf: the link itself is not behind a link, its children are.
  QVERIFY(!Util::isUnderLink(link, store, false));
  QVERIFY(!Util::isUnderLink(link + QLatin1Char('/'), store, false));
  QVERIFY(Util::isUnderLink(link + QStringLiteral("/sub"), store, false));
  QVERIFY(
      !Util::isUnderLink(root.filePath(QStringLiteral("real/sub/")), store));
  QVERIFY(
      !Util::isUnderLink(root.filePath(QStringLiteral("real/x.gpg")), store));
  QVERIFY(!Util::isUnderLink(store, store));
  QVERIFY(!Util::isUnderLink(storeDir.path(), store));
  // A path not under the store as named is judged on its own.
  QVERIFY(!Util::isUnderLink(outsideDir.path(), store));
#ifdef Q_OS_WIN
  // Windows compares names without case: a path spelled in the other case
  // is the same path, and the walk must not be skipped for it (before, the
  // prefix check was case-sensitive and a differently cased path bypassed
  // every link on the way).
  const QString entry = link + QStringLiteral("/sub/entry.gpg");
  QVERIFY2(Util::isUnderLink(entry.toUpper(), store),
           "upper-cased path must still be seen behind the link");
  QVERIFY2(Util::isUnderLink(entry.toLower(), store),
           "lower-cased path must still be seen behind the link");
  QVERIFY2(Util::isUnderLink(entry, store.toUpper()),
           "an upper-cased store root is the same store");
  QVERIFY(!Util::isUnderLink(storeDir.path().toUpper(), store));
  QVERIFY(
      !Util::isUnderLink(root.filePath(QStringLiteral("REAL/x.gpg")), store));
  QVERIFY(QDir().rmdir(link));
#endif
}

/**
 * @brief replaceFile gives a file a new name with the operating system's
 *        rename: an entry under the target name goes, a link included, and
 *        what the link pointed at is untouched (QFile::rename would fall
 *        back to copying through it); without replace, anything under the
 *        name fails the call and stays.
 */
void tst_util::replaceFileRenamesOverALinkAndNeverThroughIt() {
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QDir root(dir.path());
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
      return false;
    return f.write(bytes) == bytes.size();
  };
  const auto read = [](const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
  };
  const QString victim = QDir(outside.path()).filePath(QStringLiteral("v"));
  QVERIFY(write(victim, "precious"));

  // Replace a regular file.
  QVERIFY(write(root.filePath(QStringLiteral("a")), "new"));
  QVERIFY(write(root.filePath(QStringLiteral("b")), "old"));
  QVERIFY(Util::replaceFile(root.filePath(QStringLiteral("a")),
                            root.filePath(QStringLiteral("b")), true));
  QCOMPARE(read(root.filePath(QStringLiteral("b"))), QByteArray("new"));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("a"))));

  // No replace: the existing entry stays, the source stays.
  QVERIFY(write(root.filePath(QStringLiteral("c")), "newer"));
  QVERIFY(!Util::replaceFile(root.filePath(QStringLiteral("c")),
                             root.filePath(QStringLiteral("b")), false));
  QCOMPARE(read(root.filePath(QStringLiteral("b"))), QByteArray("new"));
  QCOMPARE(read(root.filePath(QStringLiteral("c"))), QByteArray("newer"));
  QVERIFY(Util::replaceFile(root.filePath(QStringLiteral("c")),
                            root.filePath(QStringLiteral("d")), false));
  QCOMPARE(read(root.filePath(QStringLiteral("d"))), QByteArray("newer"));

#ifndef Q_OS_WIN
  // A link under the target name, dangling or not: replaced as an entry.
  const QString linked = root.filePath(QStringLiteral("l"));
  QVERIFY(QFile::link(victim, linked));
  QVERIFY(write(root.filePath(QStringLiteral("e")), "cipher"));
  QVERIFY(Util::replaceFile(root.filePath(QStringLiteral("e")), linked, true));
  QVERIFY(!QFileInfo(linked).isSymLink());
  QCOMPARE(read(linked), QByteArray("cipher"));
  QCOMPARE(read(victim), QByteArray("precious"));
  const QString dangling = root.filePath(QStringLiteral("g"));
  QVERIFY(QFile::link(QDir(outside.path()).filePath(QStringLiteral("nope")),
                      dangling));
  QVERIFY(write(root.filePath(QStringLiteral("f")), "cipher2"));
  QVERIFY(
      !Util::replaceFile(root.filePath(QStringLiteral("f")), dangling, false));
  QVERIFY2(QFileInfo(dangling).isSymLink(), "no replace keeps the link");
  QVERIFY(!QFileInfo::exists(
      QDir(outside.path()).filePath(QStringLiteral("nope"))));
  QVERIFY(
      Util::replaceFile(root.filePath(QStringLiteral("f")), dangling, true));
  QVERIFY(!QFileInfo(dangling).isSymLink());
  QCOMPARE(read(dangling), QByteArray("cipher2"));
  QVERIFY(!QFileInfo::exists(
      QDir(outside.path()).filePath(QStringLiteral("nope"))));

  // A link under the SOURCE name, without replace: the new name is a link
  // too (a hard link to the symlink) where the filesystem allows one, and
  // nothing at all where it does not (HFS+ refuses ENOTSUP, Linux with
  // protected_hardlinks refuses a symlink the caller does not own). Never a
  // name for what the link points at: link(2) would make one on macOS and
  // the BSDs, linkat(2) with no flags does not.
  const QString planted = root.filePath(QStringLiteral("h"));
  QVERIFY(QFile::link(victim, planted));
  const QString made = root.filePath(QStringLiteral("i"));
  if (Util::replaceFile(planted, made, false)) {
    QVERIFY2(QFileInfo(made).isSymLink(),
             "the new name must not be a hard link to the link's target");
  } else {
    QVERIFY2(!QFileInfo::exists(made) && !QFileInfo(made).isSymLink(),
             "a refused link must leave no name behind");
  }
  QCOMPARE(read(victim), QByteArray("precious"));
#endif
}

/**
 * @brief Without replace, replaceFile links the new name and then removes
 *        the old one. When the old name cannot be removed (its folder is
 *        read-only), the call fails and leaves things as they were: no new
 *        name, the source in place. Reporting success there left both.
 */
void tst_util::replaceFileWithoutReplaceUndoesALinkItCannotFinish() {
#ifdef Q_OS_WIN
  QSKIP("POSIX folder permissions");
#else
  if (::geteuid() == 0) {
    QSKIP("root ignores folder permissions");
  }
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  QVERIFY(root.mkdir(QStringLiteral("ro")));
  const QString from = root.filePath(QStringLiteral("ro/entry"));
  {
    QFile f(from);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("cipher") == 6);
  }
  const QString roDir = root.filePath(QStringLiteral("ro"));
  const QFileDevice::Permissions before = QFile(roDir).permissions();
  QVERIFY(QFile(roDir).setPermissions(QFileDevice::ReadOwner |
                                      QFileDevice::ExeOwner));
  const QString to = root.filePath(QStringLiteral("entry"));
  const bool placed = Util::replaceFile(from, to, false);
  QVERIFY(QFile(roDir).setPermissions(before));
  QVERIFY2(!placed, "the source could not be removed, so this is no move");
  QVERIFY2(!QFileInfo::exists(to), "the new name must be taken away again");
  QVERIFY2(QFileInfo::exists(from), "the source must stay");
#endif
}

/**
 * @brief The object opened is the object judged: a regular file opens and
 *        reads, a symbolic link (or junction) under the name is refused
 *        although a plain QFile would read what it points to, a directory
 *        and a FIFO are refused, and a missing file fails cleanly.
 */
void tst_util::openRegularFileDoesNotFollowLinksOrOpenSpecialFiles() {
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QDir root(dir.path());
  const QString regular = root.filePath(QStringLiteral("entry.gpg"));
  {
    QFile f(regular);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("cipher");
  }
  const QString secret =
      QDir(outside.path()).filePath(QStringLiteral("secret"));
  {
    QFile f(secret);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("plain");
  }
  QFile opened;
  QVERIFY(Util::openRegularFile(regular, opened));
  QCOMPARE(opened.readAll(), QByteArrayLiteral("cipher"));
  opened.close();
  QFile missing;
  QVERIFY(
      !Util::openRegularFile(root.filePath(QStringLiteral("none")), missing));
  QVERIFY(!missing.isOpen());
  QFile directory;
  QVERIFY(!Util::openRegularFile(dir.path(), directory));

  const QString link = root.filePath(QStringLiteral("link.gpg"));
#ifdef Q_OS_WIN
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QDir::toNativeSeparators(link), QDir::toNativeSeparators(secret)});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0) {
    // A file symlink needs a privilege a runner may lack; a junction to a
    // directory needs none and is refused the same way.
    QVERIFY(QDir(outside.path()).mkpath(QStringLiteral("d")));
    QProcess junction;
    junction.start(QStringLiteral("cmd.exe"),
                   {QStringLiteral("/c"), QStringLiteral("mklink"),
                    QStringLiteral("/J"), QDir::toNativeSeparators(link),
                    QDir::toNativeSeparators(
                        QDir(outside.path()).filePath(QStringLiteral("d")))});
    QVERIFY(junction.waitForFinished(10000) && junction.exitCode() == 0);
  }
#else
  QVERIFY(QFile::link(secret, link));
  QFile through(link);
  QVERIFY2(through.open(QIODevice::ReadOnly) &&
               through.readAll() == QByteArrayLiteral("plain"),
           "a plain QFile reads through the link; that is the point");
  through.close();
#endif
  QFile linked;
  QVERIFY2(!Util::openRegularFile(link, linked),
           "a link under the name is not the file");
  QVERIFY(!linked.isOpen());
#ifndef Q_OS_WIN
  const QString fifo = root.filePath(QStringLiteral("fifo.gpg"));
  QVERIFY(::mkfifo(QFile::encodeName(fifo).constData(), 0600) == 0);
  QFile pipe;
  QVERIFY2(!Util::openRegularFile(fifo, pipe),
           "a FIFO is refused without blocking on it");
#endif
}

/**
 * @brief writeFileReplacing puts the bytes under the name owner-only through
 *        a staged sibling and a rename, leaves no temporary, refuses to
 *        replace without replace, and replaces a link under the name as an
 *        entry with its target untouched.
 */
void tst_util::writeFileReplacingStagesAndNeverWritesThroughALink() {
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QDir root(dir.path());
  const QString file = root.filePath(QStringLiteral(".gpg-id"));
  QString error;
  QVERIFY2(Util::writeFileReplacing(file, "ALICE\n", false, &error),
           qPrintable(error));
  {
    QFile f(file);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArrayLiteral("ALICE\n"));
  }
#ifndef Q_OS_WIN
  QCOMPARE(QFileInfo(file).permissions() &
               (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther |
                QFile::WriteOther),
           QFile::Permissions());
#endif
  QVERIFY(!Util::writeFileReplacing(file, "BOB\n", false, &error));
  QVERIFY2(error.contains(QStringLiteral("already exists")), qPrintable(error));
  QVERIFY(Util::writeFileReplacing(file, "BOB\n", true, &error));
  {
    QFile f(file);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArrayLiteral("BOB\n"));
  }
  QCOMPARE(root.entryList({QStringLiteral(".qtpass-*.tmp")},
                          QDir::Files | QDir::Hidden)
               .size(),
           0);
#ifndef Q_OS_WIN
  const QString victim = QDir(outside.path()).filePath(QStringLiteral("v"));
  QVERIFY(Util::writeFileReplacing(victim, "precious", false));
  const QString linked = root.filePath(QStringLiteral(".gpg-id.sig"));
  QVERIFY(QFile::link(victim, linked));
  QVERIFY(Util::writeFileReplacing(linked, "sig", true, &error));
  QVERIFY(!QFileInfo(linked).isSymLink());
  QFile v(victim);
  QVERIFY(v.open(QIODevice::ReadOnly));
  QCOMPARE(v.readAll(), QByteArrayLiteral("precious"));
#else
  // A junction under the name: MoveFileEx does not replace a directory, so
  // the write fails closed, the junction stays and its target is untouched.
  const QString target = QDir(outside.path()).filePath(QStringLiteral("t"));
  QVERIFY(QDir().mkpath(target));
  const QString junction = root.filePath(QStringLiteral(".gpg-id.sig"));
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QStringLiteral("/J"), QDir::toNativeSeparators(junction),
             QDir::toNativeSeparators(target)});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0) {
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
  QVERIFY(!Util::writeFileReplacing(junction, "sig", true, &error));
  QVERIFY2(error.contains(QStringLiteral("replace")), qPrintable(error));
  QVERIFY(QFileInfo(junction).isJunction());
  QVERIFY(QDir(target).entryList(QDir::Files | QDir::Hidden).isEmpty());
  QVERIFY(QDir().rmdir(junction));
#endif
}

/**
 * @brief copyFileReplacing copies the bytes of a regular file under the name
 *        owner-only whatever the source's mode, refuses to replace without
 *        replace and says so, replaces with it, leaves no temporary, and
 *        reads nothing through a link, a directory or a missing name (a
 *        junction on Windows).
 */
void tst_util::copyFileReplacingCopiesRegularFilesOnlyAndOwnerOnly() {
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QDir root(dir.path());
  const QString src = root.filePath(QStringLiteral("a.gpg"));
  // More than one read buffer, every position its own byte: a chunk copied
  // twice or out of order would keep the length and change the content.
  QByteArray bytes(200 * 1024, Qt::Uninitialized);
  for (int i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<char>((i * 7 + i / 251) & 0xff);
  }
  QVERIFY(Util::writeFileReplacing(src, bytes, false));
  QVERIFY(QFile::setPermissions(src, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ReadGroup | QFile::ReadOther));
  const QString dst = root.filePath(QStringLiteral("b.gpg"));
  QString error;
  QVERIFY2(Util::copyFileReplacing(src, dst, false, &error), qPrintable(error));
  {
    QFile f(dst);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), bytes);
  }
#ifndef Q_OS_WIN
  QCOMPARE(QFileInfo(dst).permissions() &
               (QFile::ReadGroup | QFile::WriteGroup | QFile::ReadOther |
                QFile::WriteOther),
           QFile::Permissions());
#endif
  QVERIFY(!Util::copyFileReplacing(src, dst, false, &error));
  QVERIFY2(error.contains(QStringLiteral("already exists")), qPrintable(error));
  {
    QFile f(dst);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), bytes);
  }
  const QString other = root.filePath(QStringLiteral("c.gpg"));
  QVERIFY(Util::writeFileReplacing(other, "other", false));
  QVERIFY2(Util::copyFileReplacing(other, dst, true, &error),
           qPrintable(error));
  {
    QFile f(dst);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArrayLiteral("other"));
  }

  // Nothing to read: a missing name, a directory; nothing appears at the
  // destination and the reason names the source.
  const QString unwritten = root.filePath(QStringLiteral("d.gpg"));
  QVERIFY(!Util::copyFileReplacing(root.filePath(QStringLiteral("none")),
                                   unwritten, false, &error));
  QVERIFY2(error.contains(QStringLiteral("Cannot read")) &&
               error.contains(QStringLiteral("none")),
           qPrintable(error));
  QVERIFY(!Util::copyFileReplacing(outside.path(), unwritten, false, &error));
  QVERIFY2(error.contains(QStringLiteral("Cannot read")), qPrintable(error));
  QVERIFY(!QFileInfo::exists(unwritten));
#ifndef Q_OS_WIN
  // A link as the source is not read through: the store would otherwise
  // gain a copy of whatever the link points at.
  const QString secret = QDir(outside.path()).filePath(QStringLiteral("s"));
  QVERIFY(Util::writeFileReplacing(secret, "hunter2", false));
  const QString link = root.filePath(QStringLiteral("l.gpg"));
  QVERIFY(QFile::link(secret, link));
  QVERIFY(!Util::copyFileReplacing(link, unwritten, false, &error));
  QVERIFY2(error.contains(QStringLiteral("Cannot read")), qPrintable(error));
  QVERIFY(!QFileInfo::exists(unwritten));
  // A link as the destination counts as taken without replace, and is
  // replaced as an entry with it: the copy is under the name, the target
  // untouched.
  QVERIFY(!Util::copyFileReplacing(src, link, false, &error));
  QVERIFY2(error.contains(QStringLiteral("already exists")), qPrintable(error));
  QVERIFY(QFileInfo(link).isSymLink());
  QVERIFY2(Util::copyFileReplacing(src, link, true, &error), qPrintable(error));
  QVERIFY(!QFileInfo(link).isSymLink());
  {
    QFile f(link);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), bytes);
  }
  QFile s(secret);
  QVERIFY(s.open(QIODevice::ReadOnly));
  QCOMPARE(s.readAll(), QByteArrayLiteral("hunter2"));
#else
  // A junction as the source is a reparse point, not a regular file: refused,
  // nothing appears at the destination.
  const QString target = QDir(outside.path()).filePath(QStringLiteral("t"));
  QVERIFY(QDir().mkpath(target));
  const QString junction = root.filePath(QStringLiteral("j.gpg"));
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QStringLiteral("/J"), QDir::toNativeSeparators(junction),
             QDir::toNativeSeparators(target)});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0) {
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
  QVERIFY(!Util::copyFileReplacing(junction, unwritten, false, &error));
  QVERIFY2(error.contains(QStringLiteral("Cannot read")), qPrintable(error));
  QVERIFY(!QFileInfo::exists(unwritten));
  QVERIFY(QDir().rmdir(junction));
#endif
  QCOMPARE(root.entryList({QStringLiteral(".qtpass-*.tmp")},
                          QDir::Files | QDir::Hidden)
               .size(),
           0);
}

/**
 * @brief On a filesystem without hard links (FAT/exFAT, some FUSE mounts) a
 *        file still gets a free name and never a taken one: first through an
 *        exclusive rename, and where that is missing too, by checking the
 *        name before renaming.
 */
void tst_util::replaceFileWithoutHardLinksStillRefusesATakenName() {
#ifndef QTPASS_FAKE_FILESYSTEM
  QSKIP("needs glibc's linkat/renameat2 to fake a filesystem without them");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  const auto read = [](const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
  };
  const auto guard = qScopeGuard([] {
    fakeNoHardLinks = false;
    fakeNoExclusiveRename = false;
  });

  for (const bool exclusiveRename : {true, false}) {
    fakeNoHardLinks = true;
    fakeNoExclusiveRename = !exclusiveRename;
    const QString tag = exclusiveRename ? QStringLiteral("renameat2")
                                        : QStringLiteral("check-then-rename");
    const QString source = root.filePath(tag + QStringLiteral(".tmp"));
    const QString taken = root.filePath(tag + QStringLiteral(".taken"));
    const QString target = root.filePath(tag);
    QVERIFY(write(source, "new") && write(taken, "other"));

    QVERIFY2(Util::replaceFile(taken, target, false), qPrintable(tag));
    QCOMPARE(read(target), QByteArray("other"));
    QVERIFY2(!QFileInfo::exists(taken), "the source name is gone");

    QVERIFY2(!Util::replaceFile(source, target, false),
             qPrintable(tag + QStringLiteral(": a taken name is refused")));
    QCOMPARE(read(target), QByteArray("other"));
    QVERIFY2(QFileInfo::exists(source), "and the source stays");
  }
#endif
}

/**
 * @brief A new entry on a store without hard links is written, and a second
 *        one under the same name is refused as existing; the 2.0 staged
 *        write only used to know linkat(), which such a filesystem refuses.
 */
void tst_util::newEntryIsWrittenOnAFilesystemWithoutHardLinks() {
#ifndef QTPASS_FAKE_FILESYSTEM
  QSKIP("needs glibc's linkat/renameat2 to fake a filesystem without them");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const auto guard = qScopeGuard([] {
    fakeNoHardLinks = false;
    fakeNoExclusiveRename = false;
  });
  fakeNoHardLinks = true;

  for (const bool exclusiveRename : {true, false}) {
    fakeNoExclusiveRename = !exclusiveRename;
    const QString entry =
        QDir(dir.path())
            .filePath(exclusiveRename ? QStringLiteral("a.gpg")
                                      : QStringLiteral("b.gpg"));
    QString error;
    QVERIFY2(Util::writeFileReplacing(entry, "first", false, &error),
             qPrintable(error));
    QVERIFY2(!Util::writeFileReplacing(entry, "second", false, &error),
             "the name is taken now");
    QVERIFY2(error.contains(QStringLiteral("already exists")),
             qPrintable(error));
    QFile f(entry);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArray("first"));
  }
  const QStringList left =
      QDir(dir.path()).entryList(QDir::Files | QDir::Hidden);
  QCOMPARE(left,
           QStringList({QStringLiteral("a.gpg"), QStringLiteral("b.gpg")}));
#endif
}

/**
 * @brief stageFileReplacing puts under the name the very file it filled: a
 *        co-writer who swaps the temporary's name for a hard link to another
 *        file (regular, so every check by name passes) or for a symlink, in
 *        the window before the rename, gets neither taken for the entry:
 *        the write is reported as failed and what sits under the name is
 *        left for the user (removing it by name could take another writer's
 *        file). The other file is never written through.
 */
void tst_util::stageFileReplacingRefusesAFileSwappedUnderItsTemporary() {
#ifdef Q_OS_WIN
  QSKIP("uses hard links and symlinks");
#else
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QDir root(dir.path());
  const QString victim = QDir(outside.path()).filePath(QStringLiteral("key"));
  QVERIFY(Util::writeFileReplacing(victim, "private key", false));
  const auto read = [](const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
  };
  // The filler plays the co-writer: the temporary it is handed is renamed
  // away and something else put under its name.
  const auto swapFor = [&](const std::function<bool(const QString &)> &plant) {
    return [&, plant](QFileDevice &staged) -> QString {
      if (staged.write("ciphertext") != 10)
        return QStringLiteral("write failed");
      const QString name = staged.fileName();
      if (!QFile::rename(name, name + QStringLiteral(".moved")) || !plant(name))
        return QStringLiteral("swap failed");
      return {};
    };
  };
  const auto hardLink = [&](const QString &name) {
    return ::link(QFile::encodeName(victim).constData(),
                  QFile::encodeName(name).constData()) == 0;
  };
  const auto symLink = [&](const QString &name) {
    return QFile::link(victim, name);
  };

  // Hard link, new name: refused; the other file's second name is left for
  // the user, untouched.
  const QString fresh = root.filePath(QStringLiteral("new.gpg"));
  QString error;
  QVERIFY(!Util::stageFileReplacing(fresh, false, swapFor(hardLink), &error));
  QVERIFY2(error.contains(QStringLiteral("swapped")), qPrintable(error));
  QCOMPARE(read(victim), QByteArray("private key"));
  QCOMPARE(read(fresh), QByteArray("private key"));
  QVERIFY(QFile::remove(fresh));

  // Hard link, replacing an entry: refused; the entry under the name is now
  // the other file (the rename did that), reported, and left for the user.
  const QString entry = root.filePath(QStringLiteral("entry.gpg"));
  QVERIFY(Util::writeFileReplacing(entry, "old ciphertext", false));
  QVERIFY(!Util::stageFileReplacing(entry, true, swapFor(hardLink), &error));
  QVERIFY2(error.contains(QStringLiteral("swapped")), qPrintable(error));
  QCOMPARE(read(victim), QByteArray("private key"));

  // Symlink, replacing: the link lands under the name as an entry and is
  // reported; nothing went through it.
  QVERIFY(Util::writeFileReplacing(entry, "old ciphertext", true));
  QVERIFY(!Util::stageFileReplacing(entry, true, swapFor(symLink), &error));
  QVERIFY2(error.contains(QStringLiteral("swapped")), qPrintable(error));
  QCOMPARE(read(victim), QByteArray("private key"));
  // Symlink, new name: refused, the link left as a link.
  QVERIFY(!Util::stageFileReplacing(fresh, false, swapFor(symLink), &error));
  QVERIFY(QFileInfo(fresh).isSymLink());
  QCOMPARE(read(victim), QByteArray("private key"));
  QVERIFY(QFile::remove(fresh));

  // The moved-away temporaries are the test's own mess.
  for (const QString &leftover : root.entryList({QStringLiteral(".qtpass-*")},
                                                QDir::Files | QDir::Hidden))
    QFile::remove(root.filePath(leftover));
  // And an honest fill still lands.
  QVERIFY2(Util::stageFileReplacing(
               fresh, false,
               [](QFileDevice &staged) -> QString {
                 return staged.write("fine") == 4 ? QString()
                                                  : QStringLiteral("no");
               },
               &error),
           qPrintable(error));
  QCOMPARE(read(fresh), QByteArray("fine"));
#endif
}

/**
 * @brief removeTree takes a folder down like rm -rf: nested folders and
 *        hidden files go, a symlink inside goes as an entry and its target
 *        is left alone, and a folder that is itself a symlink is removed as
 *        a link, not emptied.
 */
void tst_util::removeTreeDoesNotFollowSymlinks() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  QVERIFY(root.mkpath(QStringLiteral("folder/.hidden")));
  for (const QString &path :
       {root.filePath(QStringLiteral("folder/a.gpg")),
        root.filePath(QStringLiteral("folder/.hidden/b.gpg")),
        outside.filePath(QStringLiteral("secret.gpg"))}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("folder/dir-link"))));
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("secret.gpg")),
                      root.filePath(QStringLiteral("folder/file-link.gpg"))));
  QVERIFY(Util::removeTree(root.filePath(QStringLiteral("folder"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("folder"))));
  QVERIFY(QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))));

  // The folder to remove is itself a link: the link goes, the target stays.
  // With a trailing separator too, which is how the tree names a folder and
  // what makes lstat("link/") look at the target instead.
  for (const QString &suffix : {QString(), QStringLiteral("/")}) {
    QVERIFY(QFile::link(outsideDir.path(),
                        root.filePath(QStringLiteral("linked-folder"))));
    QVERIFY(Util::removeTree(root.filePath(QStringLiteral("linked-folder")) +
                             suffix));
    QVERIFY(
        !QFileInfo(root.filePath(QStringLiteral("linked-folder"))).isSymLink());
    QVERIFY2(
        QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))),
        qPrintable(
            QStringLiteral("target emptied with suffix '%1'").arg(suffix)));
  }

  QVERIFY2(!Util::removeTree(root.filePath(QStringLiteral("missing"))),
           "a folder that is not there is not reported as removed");
#endif
}

/**
 * @brief QDir::removeRecursively() empties a junction's target; removeTree
 *        removes the junction and leaves the target alone.
 */
void tst_util::removeTreeDoesNotFollowJunctions() {
#ifndef Q_OS_WIN
  QSKIP("junctions exist on NTFS only");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  QVERIFY(root.mkpath(QStringLiteral("folder")));
  for (const QString &path : {root.filePath(QStringLiteral("folder/a.gpg")),
                              outside.filePath(QStringLiteral("secret.gpg"))}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QProcess cmd;
  cmd.start(QStringLiteral("cmd.exe"),
            {QStringLiteral("/c"), QStringLiteral("mklink"),
             QStringLiteral("/J"),
             QDir::toNativeSeparators(
                 root.filePath(QStringLiteral("folder/junction"))),
             QDir::toNativeSeparators(outsideDir.path())});
  if (!cmd.waitForFinished(10000) || cmd.exitCode() != 0 ||
      !QFileInfo(root.filePath(QStringLiteral("folder/junction")))
           .isJunction()) {
    if (qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
      QFAIL("could not create a junction on the CI runner");
    }
    QSKIP("could not create a junction here");
  }
  QVERIFY(Util::removeTree(root.filePath(QStringLiteral("folder"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("folder"))));
  QVERIFY2(QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))),
           "the junction's target must be untouched");
#endif
}

QString tst_util::writeScript(const QString &path, const QByteArray &body) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    return {};
  }
  f.write("#!/bin/sh\n");
  f.write(body);
  f.close();
  if (!QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner |
                                       QFile::ExeOwner)) {
    return {};
  }
  return path;
}

/**
 * @brief PASSWORD_STORE_DIR in the environment names the store, tilde
 *        included, ahead of the platform default. Util snapshots the
 *        environment on first use, so this runs before any other test
 *        touches Util; the variable is unset again afterwards.
 */
void tst_util::findPasswordStoreHonoursPasswordStoreDir() {
  const bool had = qEnvironmentVariableIsSet("PASSWORD_STORE_DIR");
  const QByteArray previous = qgetenv("PASSWORD_STORE_DIR");
  const auto restore = qScopeGuard([had, previous] {
    if (had) {
      qputenv("PASSWORD_STORE_DIR", previous);
    } else {
      qunsetenv("PASSWORD_STORE_DIR");
    }
  });
  qputenv("PASSWORD_STORE_DIR", "~/qtpass-store-from-env");
  const QString result = Util::findPasswordStore();
  QCOMPARE(result,
           Util::normalizeFolderPath(QDir::cleanPath(
               QDir::homePath() + QStringLiteral("/qtpass-store-from-env"))));
  QVERIFY2(!result.contains(u'~'), qPrintable(result));
  QVERIFY2(!result.contains(QStringLiteral(".password-store")),
           qPrintable(result));
}

/**
 * @brief A WSLENV that is already set (the user forwards their own
 *        variables) keeps its entries and gains QtPass's, each exactly once,
 *        instead of being replaced or getting a duplicate appended.
 */
void tst_util::wslenvMergesIntoAnInheritedEntry() {
  const bool had = qEnvironmentVariableIsSet("WSLENV");
  const QByteArray previous = qgetenv("WSLENV");
  const auto restore = qScopeGuard([had, previous] {
    if (had) {
      qputenv("WSLENV", previous);
    } else {
      qunsetenv("WSLENV");
    }
  });
  qputenv("WSLENV", "MY_VAR/u:PASSWORD_STORE_DIR/p");
  TestPass pass;
  AppSettings s;
  pass.init(s);
  const QStringList parts =
      pass.environment().value(QStringLiteral("WSLENV")).split(u':');
  QCOMPARE(parts.first(), QStringLiteral("MY_VAR/u"));
  QCOMPARE(parts.count(QStringLiteral("PASSWORD_STORE_DIR/p")), 1);
  QCOMPARE(parts.count(QStringLiteral("PASSWORD_STORE_SIGNING_KEY/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("PASSWORD_STORE_GENERATED_LENGTH/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("PASSWORD_STORE_CHARACTER_SET/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("PASSWORD_STORE_GPG_OPTS/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("GIT_CEILING_DIRECTORIES/p")), 1);
  QCOMPARE(parts.count(QStringLiteral("GIT_LITERAL_PATHSPECS/u")), 1);
  // The bare-repository guard's entries (the count and each numbered pair;
  // one pair unless the environment brought its own).
  const int gitConfigCount =
      pass.environment().value(QStringLiteral("GIT_CONFIG_COUNT")).toInt();
  QCOMPARE(parts.count(QStringLiteral("GIT_CONFIG_COUNT/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("GIT_CONFIG_KEY_0/u")), 1);
  QCOMPARE(parts.count(QStringLiteral("GIT_CONFIG_VALUE_0/u")), 1);
  const int parameters =
      pass.environment().contains(QStringLiteral("GIT_CONFIG_PARAMETERS")) ? 1
                                                                           : 0;
  QCOMPARE(parts.size(), 9 + 2 * gitConfigCount + parameters);
}

/**
 * @brief A gpgHome that is gone while GNUPGHOME is set in the environment
 *        hands gpg the inherited GNUPGHOME and says which one in the status
 *        message (#1711 with an inherited home).
 */
void tst_util::gpgHomeMissingFallsBackToInheritedGnupghome() {
  QTemporaryDir inherited;
  QVERIFY2(inherited.isValid(), "temporary GPG home should be creatable");
  QString gone;
  {
    QTemporaryDir dir;
    QVERIFY2(dir.isValid(), "temporary GPG home should be creatable");
    gone = dir.path();
  }
  QVERIFY2(!QDir(gone).exists(), "temporary directory should be gone");
  const bool had = qEnvironmentVariableIsSet("GNUPGHOME");
  const QByteArray previous = qgetenv("GNUPGHOME");
  const auto restore = qScopeGuard([had, previous] {
    if (had) {
      qputenv("GNUPGHOME", previous);
    } else {
      qunsetenv("GNUPGHOME");
    }
  });
  qputenv("GNUPGHOME", QFile::encodeName(inherited.path()));

  TestPass pass;
  QSignalSpy status(&pass, &Pass::statusMsg);
  AppSettings s;
  s.gpgHome = gone;
  QTest::ignoreMessage(QtWarningMsg,
                       QRegularExpression("does not exist; using GNUPGHOME"));
  pass.init(s);
  QCOMPARE(pass.environment().value(QStringLiteral("GNUPGHOME")),
           inherited.path());
  QCOMPARE(status.count(), 1);
  const QString message = status.at(0).at(0).toString();
  QVERIFY2(message.contains(gone), qPrintable(message));
  QVERIFY2(message.contains(inherited.path()), qPrintable(message));
  QVERIFY2(!message.contains(QStringLiteral("default keyring")),
           qPrintable(message));
}

/**
 * @brief With pwgen enabled the configured flags reach pwgen in the order it
 *        needs (--secure first, then the letter and digit switches, then the
 *        length) and its output is the password, minus the trailing newline.
 */
void tst_util::generatePasswordPwgenPassesTheConfiguredFlags() {
#ifdef Q_OS_WIN
  QSKIP("fake pwgen is a POSIX shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString pwgen = writeScript(tmp.filePath(QStringLiteral("pwgen")),
                                    "printf '%s,' \"$@\"\nprintf '\\n'\n");
  QVERIFY(!pwgen.isEmpty());
  TestPass pass;
  QSignalSpy critical(&pass, &Pass::critical);
  AppSettings s;
  s.usePwgen = true;
  s.pwgenExecutable = pwgen;
  pass.init(s);
  const QString result = pass.generatePassword(12, QStringLiteral("abc"));
  QCOMPARE(result, QStringLiteral("-1,--secure,--capitalize,--numerals,12,"));
  QVERIFY2(!result.contains(u'\n'), "newlines are stripped from pwgen output");
  QCOMPARE(critical.count(), 0);
#endif
}

/**
 * @brief Memorable passwords drop --secure, the avoid switches negate the
 *        letter and digit flags, and useSymbols adds --symbols before the
 *        length.
 */
void tst_util::generatePasswordPwgenNegatedFlags() {
#ifdef Q_OS_WIN
  QSKIP("fake pwgen is a POSIX shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString pwgen = writeScript(tmp.filePath(QStringLiteral("pwgen")),
                                    "printf '%s,' \"$@\"\nprintf '\\n'\n");
  QVERIFY(!pwgen.isEmpty());
  TestPass pass;
  AppSettings s;
  s.usePwgen = true;
  s.pwgenExecutable = pwgen;
  s.lessRandom = true;
  s.avoidCapitals = true;
  s.avoidNumbers = true;
  s.useSymbols = true;
  pass.init(s);
  QCOMPARE(pass.generatePassword(8, QString()),
           QStringLiteral("-1,--no-capitalize,--no-numerals,--symbols,8,"));
#endif
}

/**
 * @brief A pwgen that exits 0 and prints nothing is reported too: Generate
 *        would otherwise do nothing, and OK then saves an empty (or, on
 *        Edit, the old) password (scan finding ANT-2026-XSIWQDME).
 */
void tst_util::generatePasswordPwgenEmptyOutputIsReported() {
#ifdef Q_OS_WIN
  QSKIP("fake pwgen is a POSIX shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString pwgen =
      writeScript(tmp.filePath(QStringLiteral("pwgen")), "printf '\\n'\n");
  QVERIFY(!pwgen.isEmpty());
  TestPass pass;
  QSignalSpy critical(&pass, &Pass::critical);
  AppSettings s;
  s.usePwgen = true;
  s.pwgenExecutable = pwgen;
  pass.init(s);
  QVERIFY(pass.generatePassword(12, QString()).isEmpty());
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.first().at(0).toString(),
           QStringLiteral("Password generation failed"));
  QVERIFY2(critical.first().at(1).toString().contains(pwgen),
           qPrintable(critical.first().at(1).toString()));
#endif
}

/**
 * @brief A pwgen that exits non-zero yields an empty password and nothing
 *        else: no critical dialog, no stray output used as a password.
 */
void tst_util::generatePasswordPwgenFailureYieldsEmpty() {
#ifdef Q_OS_WIN
  QSKIP("fake pwgen is a POSIX shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString pwgen = writeScript(tmp.filePath(QStringLiteral("pwgen")),
                                    "echo notapassword\nexit 3\n");
  QVERIFY(!pwgen.isEmpty());
  TestPass pass;
  QSignalSpy critical(&pass, &Pass::critical);
  AppSettings s;
  s.usePwgen = true;
  s.pwgenExecutable = pwgen;
  pass.init(s);
  QVERIFY2(pass.generatePassword(16, QString()).isEmpty(),
           "a failing pwgen must not hand out its output as a password");
  // The failure is reported (not silent), as a zero length or empty charset
  // is, so Generate does not quietly do nothing and OK save an empty password.
  QCOMPARE(critical.count(), 1);
#endif
}

/**
 * @brief When neither the requested charset nor the ALLCHARS fallback has a
 *        single character, no password is made up and the user is told.
 */
void tst_util::generatePasswordNoCharactersAtAllIsCritical() {
  TestPass pass;
  QSignalSpy critical(&pass, &Pass::critical);
  AppSettings s;
  s.usePwgen = false;
  s.passwordConfiguration.Characters[PasswordConfiguration::ALLCHARS].clear();
  pass.init(s);
  QVERIFY2(pass.generatePassword(8, QString()).isEmpty(),
           "no password can be made from an empty character set");
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.at(0).at(0).toString(),
           QStringLiteral("No characters chosen"));
  QVERIFY2(critical.at(0).at(1).toString().contains(
               QStringLiteral("no characters to choose from")),
           qPrintable(critical.at(0).at(1).toString()));
}

/**
 * @brief The raw generator refuses an empty charset and a zero length rather
 *        than indexing into nothing.
 */
void tst_util::generateRandomPasswordEmptyInputsYieldEmpty() {
  TestPass pass;
  QVERIFY2(pass.callGenerateRandomPassword(QString(), 8).isEmpty(),
           "an empty charset yields no password");
  QVERIFY2(pass.callGenerateRandomPassword(QStringLiteral("abc"), 0).isEmpty(),
           "a zero length yields no password");
  QCOMPARE(pass.callGenerateRandomPassword(QStringLiteral("z"), 4),
           QStringLiteral("zzzz"));
}

/**
 * @brief A gpg that cannot be asked for its version, or one older than 2.1,
 *        gets the RSA batch template rather than the Ed25519 one.
 */
void tst_util::getDefaultKeyTemplateFallsBackToRsa() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString missing = tmp.filePath(QStringLiteral("no-such-gpg"));
  QVERIFY2(!Pass::gpgSupportsEd25519(missing),
           "a gpg that cannot run does not support Ed25519");
  const QString rsa = Pass::getDefaultKeyTemplate(missing);
  QVERIFY2(rsa.contains(QStringLiteral("Key-Type: RSA")), qPrintable(rsa));
  QVERIFY2(!rsa.contains(QStringLiteral("Ed25519")), qPrintable(rsa));
#ifndef Q_OS_WIN
  const QString old = writeScript(tmp.filePath(QStringLiteral("gpg")),
                                  "echo 'gpg (GnuPG) 1.4.23'\n");
  QVERIFY(!old.isEmpty());
  QVERIFY2(!Pass::gpgSupportsEd25519(old), "GnuPG 1.4 predates Ed25519");
  const QString oldTemplate = Pass::getDefaultKeyTemplate(old);
  QVERIFY2(oldTemplate.contains(QStringLiteral("Key-Type: RSA")),
           qPrintable(oldTemplate));
  const QString modern = writeScript(tmp.filePath(QStringLiteral("gpg2")),
                                     "echo 'gpg (GnuPG) 2.4.5'\n");
  QVERIFY(!modern.isEmpty());
  QVERIFY2(Pass::gpgSupportsEd25519(modern), "GnuPG 2.4 supports Ed25519");
  const QString modernTemplate = Pass::getDefaultKeyTemplate(modern);
  QVERIFY2(modernTemplate.contains(QStringLiteral("Key-Curve: Ed25519")),
           qPrintable(modernTemplate));
#endif
}

/**
 * @brief For a WSL-routed gpg, gpgconf is the one next to that gpg, run in
 *        the same distribution through --exec; a WSL command that is not gpg
 *        or does not parse falls back to the Windows gpgconf.
 */
void tst_util::resolveGpgconfCommandWslRunsGpgconfNextToGpg() {
  auto r = Pass::resolveGpgconfCommand(QStringLiteral("wsl /usr/bin/gpg"));
  QVERIFY2(r.program.endsWith(QStringLiteral("wsl"), Qt::CaseInsensitive),
           qPrintable(r.program));
  QCOMPARE(r.arguments, QStringList({QStringLiteral("--exec"),
                                     QStringLiteral("/usr/bin/gpgconf")}));

  r = Pass::resolveGpgconfCommand(QStringLiteral("wsl.exe -d Debian gpg"));
  QCOMPARE(r.arguments,
           QStringList({QStringLiteral("-d"), QStringLiteral("Debian"),
                        QStringLiteral("--exec"), QStringLiteral("gpgconf")}));

  r = Pass::resolveGpgconfCommand(QStringLiteral("wsl bash"));
  QCOMPARE(r.program, QStringLiteral("gpgconf"));
  QCOMPARE(r.arguments, QStringList());

  r = Pass::resolveGpgconfCommand(QStringLiteral("wsl sh -c gpg"));
  QCOMPARE(r.program, QStringLiteral("gpgconf"));
  QCOMPARE(r.arguments, QStringList());
}

/**
 * @brief A relative gpg path with a directory part is not searched for a
 *        sibling gpgconf: the fallback is the gpgconf on PATH.
 */
void tst_util::resolveGpgconfCommandRelativePathFallsBack() {
  const auto r = Pass::resolveGpgconfCommand(QStringLiteral("tools/gnupg/gpg"));
  QCOMPARE(r.program, QStringLiteral("gpgconf"));
  QCOMPARE(r.arguments, QStringList());
}

/**
 * @brief An absolute gpg path yields the executable gpgconf in the same
 *        directory, with no arguments; a gpgconf there that is not
 *        executable does not count.
 */
void tst_util::resolveGpgconfCommandFindsGpgconfNextToGpg() {
#ifdef Q_OS_WIN
  QSKIP("the executable bit is a POSIX notion");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  const QString gpgconf = tmp.filePath(QStringLiteral("gpgconf"));
  {
    QFile plain(gpgconf);
    QVERIFY(plain.open(QIODevice::WriteOnly));
    plain.write("not a program");
  }
  QVERIFY(QFile::setPermissions(gpgconf, QFile::ReadOwner | QFile::WriteOwner));
  auto r = Pass::resolveGpgconfCommand(gpg);
  QCOMPARE(r.program, QStringLiteral("gpgconf"));

  QVERIFY(!writeScript(gpgconf, "exit 0\n").isEmpty());
  r = Pass::resolveGpgconfCommand(gpg);
  QCOMPARE(r.program, gpgconf);
  QCOMPARE(r.arguments, QStringList());
#endif
}

/**
 * @brief GenerateGPGKeys first asks the gpgconf next to the configured gpg to
 *        kill the agent, then runs gpg --gen-key --no-tty --batch with the
 *        batch on stdin, and reports its output.
 */
void tst_util::generateGpgKeysKillsAgentAndFeedsTheBatch() {
#ifdef Q_OS_WIN
  QSKIP("fake gpg and gpgconf are POSIX shell scripts");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QByteArray dir = QFile::encodeName(tmp.path());
  const QString gpgconf =
      writeScript(tmp.filePath(QStringLiteral("gpgconf")),
                  "echo \"$@\" > '" + dir + "/gpgconf.args'\nexit 0\n");
  QVERIFY(!gpgconf.isEmpty());
  const QString gpg =
      writeScript(tmp.filePath(QStringLiteral("gpg")),
                  "cat > '" + dir + "/batch.txt'\necho \"$@\" > '" + dir +
                      "/gpg.args'\necho generated\n");
  QVERIFY(!gpg.isEmpty());
  // Fail here rather than let a fallback to the gpgconf on PATH kill the
  // developer's own gpg-agent (a noexec temp mount would do that).
  QCOMPARE(Pass::resolveGpgconfCommand(gpg).program, gpgconf);

  TestPass pass;
  AppSettings s;
  s.gpgExecutable = gpg;
  s.passStore = tmp.path();
  pass.init(s);
  QSignalSpy done(&pass, &Pass::finishedGenerateGPGKeys);
  QSignalSpy failed(&pass, &Pass::generateGPGKeysFailed);
  const QString batch = QStringLiteral("%echo test\nKey-Type: RSA\n%commit\n");
  pass.GenerateGPGKeys(batch);
  QVERIFY2(done.wait(TEST_SIGNAL_TIMEOUT_MS),
           "key generation must report completion");
  QCOMPARE(failed.count(), 0);
  QVERIFY2(done.at(0).at(0).toString().contains(QStringLiteral("generated")),
           qPrintable(done.at(0).at(0).toString()));

  const auto slurp = [&tmp](const QString &name) {
    QFile f(tmp.filePath(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll())
                                       : QStringLiteral("<unreadable>");
  };
  QCOMPARE(slurp(QStringLiteral("gpgconf.args")).trimmed(),
           QStringLiteral("--kill gpg-agent"));
  QCOMPARE(slurp(QStringLiteral("gpg.args")).trimmed(),
           QStringLiteral("--gen-key --no-tty --batch"));
  QCOMPARE(slurp(QStringLiteral("batch.txt")), batch);
#endif
}

/**
 * @brief A gpgconf that cannot kill the agent is logged and key generation
 *        goes ahead regardless: a stale agent is a nuisance, not a blocker.
 */
void tst_util::generateGpgKeysWarnsWhenGpgconfFails() {
#ifdef Q_OS_WIN
  QSKIP("fake gpg and gpgconf are POSIX shell scripts");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString gpgconf =
      writeScript(tmp.filePath(QStringLiteral("gpgconf")), "exit 1\n");
  QVERIFY(!gpgconf.isEmpty());
  const QString gpg = writeScript(tmp.filePath(QStringLiteral("gpg")),
                                  "cat > /dev/null\necho generated\n");
  QVERIFY(!gpg.isEmpty());
  // Fail here rather than let a fallback to the gpgconf on PATH kill the
  // developer's own gpg-agent (a noexec temp mount would do that).
  QCOMPARE(Pass::resolveGpgconfCommand(gpg).program, gpgconf);

  TestPass pass;
  AppSettings s;
  s.gpgExecutable = gpg;
  s.passStore = tmp.path();
  pass.init(s);
  QSignalSpy done(&pass, &Pass::finishedGenerateGPGKeys);
  QSignalSpy failed(&pass, &Pass::generateGPGKeysFailed);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  // An ignoreMessage that never arrives fails the test: this is the
  // assertion that the failed kill was logged.
  QTest::ignoreMessage(QtWarningMsg,
                       QRegularExpression("Failed to kill gpg-agent"));
  pass.GenerateGPGKeys(QStringLiteral("%commit\n"));
  QVERIFY2(done.wait(TEST_SIGNAL_TIMEOUT_MS),
           "key generation must still run when gpgconf fails");
  QCOMPARE(failed.count(), 0);
  QCOMPARE(errSpy.count(), 0);
  QCOMPARE(done.at(0).at(0).toString().trimmed(), QStringLiteral("generated"));
#endif
}

/**
 * @brief listKeys() returns no users at all when gpg fails, rather than
 *        parsing whatever a failing gpg printed.
 */
void tst_util::listKeysReturnsNothingWhenGpgFails() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  TestPass pass;
  AppSettings s;
  s.gpgExecutable = tmp.filePath(QStringLiteral("no-such-gpg"));
  pass.init(s);
  QVERIFY2(
      pass.listKeys(QStringList{QStringLiteral("alice@example.com")}, false)
          .isEmpty(),
      "a gpg that cannot be started lists no keys");
#ifndef Q_OS_WIN
  // The same listing with a clean exit parses to one key: the empty result
  // below is the exit code's doing, not the parser's.
  const QByteArray listing =
      "echo 'pub:u:2048:1:0123456789ABCDEF:1::::::scESC:'\n"
      "echo 'uid:u::::1::0::Alice <alice@example.com>:'\n";
  const QString goodGpg =
      writeScript(tmp.filePath(QStringLiteral("gpg-ok")), listing + "exit 0\n");
  QVERIFY(!goodGpg.isEmpty());
  s.gpgExecutable = goodGpg;
  pass.init(s);
  const QList<UserInfo> parsed =
      pass.listKeys(QStringList{QStringLiteral("alice")}, true);
  QCOMPARE(parsed.size(), 1);
  QCOMPARE(parsed.first().key_id, QStringLiteral("0123456789ABCDEF"));

  const QString gpg =
      writeScript(tmp.filePath(QStringLiteral("gpg")), listing + "exit 2\n");
  QVERIFY(!gpg.isEmpty());
  s.gpgExecutable = gpg;
  pass.init(s);
  QVERIFY2(pass.listKeys(QStringList{QStringLiteral("alice")}, true).isEmpty(),
           "a non-zero gpg exit discards the output of a search");
  // The whole keyring is another matter (scan finding ANT-2026-S38OMDEL):
  // gpg exits 2 after a complete listing when it could not handle one key,
  // and that key must not empty the Users dialog.
  for (const bool secret : {false, true}) {
    const QList<UserInfo> all = pass.listKeys(QString(), secret);
    QCOMPARE(all.size(), 1);
    QCOMPARE(all.first().key_id, QStringLiteral("0123456789ABCDEF"));
  }
  // Any other failure still lists nothing.
  const QString broken =
      writeScript(tmp.filePath(QStringLiteral("gpg-1")), listing + "exit 1\n");
  QVERIFY(!broken.isEmpty());
  s.gpgExecutable = broken;
  pass.init(s);
  QVERIFY(pass.listKeys().isEmpty());
#endif
}

/**
 * @brief An "encryption failed" without a more specific reason gets the
 *        generic friendly message, not the missing-recipient one.
 */
void tst_util::gpgErrorMessageGenericEncryptionFailed() {
  const QString msg = gpgErrorMessage(
      QStringLiteral("gpg: [stdin]: encryption failed: Bad session key"));
  QVERIFY2(msg.contains(QStringLiteral("Check that your GPG key is valid")),
           qPrintable(msg));
  QVERIFY2(!msg.contains(QStringLiteral("recipient")), qPrintable(msg));
}

/**
 * @brief A failed insert with a recognised gpg error reports the friendly
 *        message first and gpg's human-readable lines after it, with the
 *        [GNUPG:] status lines and carriage returns taken out.
 */
void tst_util::passFinishedInsertErrorIsFriendlyWithHumanLines() {
  TestPass pass;
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  QSignalSpy okSpy(&pass, &Pass::finishedInsert);
  const QString err = QStringLiteral("[GNUPG:] KEYEXPIRED 1700000000\r\n"
                                     "gpg: key DEADBEEF: key has expired\r\n"
                                     "[GNUPG:] FAILURE encrypt 1\n");
  pass.callPassFinished(static_cast<int>(Enums::PASS_INSERT), 2, QString(),
                        err);
  QCOMPARE(okSpy.count(), 0);
  QCOMPARE(errSpy.count(), 1);
  QCOMPARE(errSpy.at(0).at(0).toInt(), 2);
  const QString message = errSpy.at(0).at(1).toString();
  const QString friendly = gpgErrorMessage(err);
  QVERIFY2(!friendly.isEmpty(), "KEYEXPIRED must map to a friendly message");
  QCOMPARE(message, friendly + QStringLiteral("\n\n") +
                        QStringLiteral("gpg: key DEADBEEF: key has expired"));
  QVERIFY2(!message.contains(QStringLiteral("[GNUPG:]")), qPrintable(message));
  QVERIFY2(!message.contains(u'\r'), qPrintable(message));
  QCOMPARE(failedSpy.count(), 1);
  QCOMPARE(failedSpy.at(0).at(0).toString(), message);
  QVERIFY2(!failedSpy.at(0).at(1).toBool(),
           "the base Pass never claims the entry was written");
}

/**
 * @brief Any failed insert, with or without a recognised gpg error, reaches
 *        the password dialog through insertFailed (#1944); other commands
 *        failing do not.
 */
void tst_util::passFinishedInsertErrorEmitsInsertFailed() {
  TestPass pass;
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  pass.callPassFinished(static_cast<int>(Enums::PASS_INSERT), 1, QString(),
                        QStringLiteral("fatal: unable to write index\n"));
  QCOMPARE(failedSpy.count(), 1);
  QCOMPARE(failedSpy.at(0).at(0).toString(),
           QStringLiteral("fatal: unable to write index\n"));
  QCOMPARE(errSpy.count(), 1);

  pass.callPassFinished(static_cast<int>(Enums::GIT_PUSH), 1, QString(),
                        QStringLiteral("rejected\n"));
  QCOMPARE(failedSpy.count(), 1);

  // Written, and a git step after it failed: the dialog closes on that, so
  // the backend says it in a box of its own; not when nothing was written.
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.callPassFinished(static_cast<int>(Enums::PASS_INSERT), 1, QString(),
                        QStringLiteral("gpg: no public key\n"));
  QCOMPARE(criticalSpy.count(), 0);
  pass.setInsertPlaced(true);
  pass.callPassFinished(static_cast<int>(Enums::PASS_INSERT), 1, QString(),
                        QStringLiteral("error: gpg failed to sign the data\n"));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Saved, not committed"));
  QVERIFY(criticalSpy.first().at(1).toString().contains(
      QStringLiteral("failed to sign")));
}

/**
 * @brief When gpg printed nothing but status lines, the friendly message
 *        stands alone instead of being followed by an empty block.
 */
void tst_util::passFinishedInsertErrorOnlyStatusLinesIsFriendlyOnly() {
  TestPass pass;
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  const QString err =
      QStringLiteral("[GNUPG:] KEYREVOKED\n[GNUPG:] FAILURE encrypt 1\n");
  pass.callPassFinished(static_cast<int>(Enums::PASS_INSERT), 2, QString(),
                        err);
  QCOMPARE(errSpy.count(), 1);
  QCOMPARE(errSpy.at(0).at(1).toString(), gpgErrorMessage(err));
}

/**
 * @brief A failed key generation reaches the keygen dialog through
 *        generateGPGKeysFailed and the interface through processErrorExit,
 *        both with gpg's stderr; the success signal stays silent.
 */
void tst_util::passFinishedGenkeysErrorEmitsFailed() {
  TestPass pass;
  QSignalSpy failed(&pass, &Pass::generateGPGKeysFailed);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  QSignalSpy done(&pass, &Pass::finishedGenerateGPGKeys);
  const QString err = QStringLiteral("gpg: agent_genkey failed: Timeout");
  pass.callPassFinished(static_cast<int>(Enums::GPG_GENKEYS), 2, QString(),
                        err);
  QCOMPARE(failed.count(), 1);
  QCOMPARE(failed.at(0).at(0).toString(), err);
  QCOMPARE(errSpy.count(), 1);
  QCOMPARE(errSpy.at(0).at(0).toInt(), 2);
  QCOMPARE(errSpy.at(0).at(1).toString(), err);
  QCOMPARE(done.count(), 0);
}

/**
 * @brief The input-less executeWrapper runs the command in the store with
 *        the given arguments and its completion arrives as the process's
 *        finished signal with the captured output.
 */
void tst_util::executeWrapperWithoutInputRunsTheCommand() {
#ifdef Q_OS_WIN
  QSKIP("fake command is a POSIX shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString tool = writeScript(tmp.filePath(QStringLiteral("tool")),
                                   "echo \"args:$*\"\npwd\n");
  QVERIFY(!tool.isEmpty());
  TestPass pass;
  AppSettings s;
  s.passStore = tmp.path();
  pass.init(s);
  QSignalSpy done(&pass, &Pass::finishedInit);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);
  pass.callExecuteWrapper(Enums::PASS_INIT, tool,
                          {QStringLiteral("one"), QStringLiteral("two")});
  QVERIFY2(done.wait(TEST_SIGNAL_TIMEOUT_MS), "the command must finish");
  QCOMPARE(errSpy.count(), 0);
  const QStringList lines = done.at(0).at(0).toString().split(u'\n');
  QCOMPARE(lines.value(0), QStringLiteral("args:one two"));
  QCOMPARE(QFileInfo(lines.value(1)).canonicalFilePath(),
           QFileInfo(tmp.path()).canonicalFilePath());
#endif
}

/**
 * @brief An entry behind a symlink in the store is refused: the interface is
 *        armed and released in one go (startingExecuteWrapper, critical,
 *        processErrorExit) and told why; a plain entry passes silently.
 */
void tst_util::refuseLinkedPathRefusesAndReleasesTheUi() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir store;
  QTemporaryDir outside;
  QVERIFY(store.isValid() && outside.isValid());
  QVERIFY(QFile::link(outside.path(),
                      QDir(store.path()).filePath(QStringLiteral("linked"))));
  TestPass pass;
  AppSettings s;
  s.passStore = store.path();
  pass.init(s);
  QSignalSpy starting(&pass, &Pass::startingExecuteWrapper);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy errSpy(&pass, &Pass::processErrorExit);

  QVERIFY2(!pass.callRefuseLinkedPath(QStringLiteral("plain/entry.gpg")),
           "an entry not behind a link is not refused");
  QCOMPARE(starting.count(), 0);
  QCOMPARE(critical.count(), 0);

  QVERIFY2(!pass.callRefuseLinkedPath(QStringLiteral("linked"),
                                      TestPass::LinkScope::ParentsOnly),
           "a removal judges only the folders above the link");
  QCOMPARE(critical.count(), 0);

  QVERIFY2(pass.callRefuseLinkedPath(QStringLiteral("linked/entry.gpg")),
           "an entry behind a link is refused");
  QCOMPARE(starting.count(), 1);
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.at(0).at(0).toString(),
           QStringLiteral("Not part of the store"));
  const QString why = critical.at(0).at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("linked/entry.gpg")), qPrintable(why));
  QVERIFY2(why.contains(QStringLiteral("symbolic link")), qPrintable(why));
  QCOMPARE(errSpy.count(), 1);
  QCOMPARE(errSpy.at(0).at(0).toInt(), 1);
  QCOMPARE(errSpy.at(0).at(1).toString(), why);
#endif
}

/**
 * @brief A path spelled through a linked store root's target breaks the
 *        class's path rule and is logged, unless the caller places it
 *        itself (Init()); either way it is not refused for that alone.
 */
void tst_util::refuseLinkedPathWarnsOnlyOnAnUnplacedTargetSpelling() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir base;
  QVERIFY(base.isValid());
  const QString target = QDir(base.path()).filePath(QStringLiteral("target"));
  const QString root = QDir(base.path()).filePath(QStringLiteral("root"));
  QVERIFY(QDir().mkpath(target));
  QVERIFY(QFile::link(target, root));
  TestPass pass;
  AppSettings s;
  s.passStore = root;
  pass.init(s);
  // Through the canonical target, as the link resolves: where the temporary
  // directory itself lies behind a link (/var on macOS), the plain target
  // path is under neither spelling of the root.
  const QString spelled = QDir(QFileInfo(target).canonicalFilePath())
                              .filePath(QStringLiteral("entry.gpg"));
  const QRegularExpression warning(QStringLiteral("spelled through"));

  QTest::failOnWarning(warning);
  QVERIFY(!pass.callRefuseLinkedPath(spelled,
                                     TestPass::LinkScope::EntryAndParents,
                                     TestPass::PathSpelling::PlacedByCaller));
  // ignoreMessage() wins over failOnWarning(), and fails the test when the
  // warning does not come.
  QTest::ignoreMessage(QtWarningMsg, warning);
  QVERIFY(!pass.callRefuseLinkedPath(spelled));
#endif
}

/**
 * @brief With a signing key configured, a folder that has no .gpg-id yet (a
 *        new store) is Verified with nothing to preselect: there is nothing
 *        to check and no gpg is run; without a signing key it is Unsigned.
 */
void tst_util::recipientsForEditingSignedStoreWithoutListIsVerified() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  TestPass pass;
  AppSettings s;
  s.passStore = store.path();
  s.gpgExecutable = QDir(store.path()).filePath(QStringLiteral("no-gpg"));
  s.passSigningKey = QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  pass.init(s);
  auto r = pass.recipientsForEditing(QString(), store.path());
  QVERIFY2(r.state == Pass::RecipientsForEditing::State::Verified,
           "a signed store without a list yet is Verified");
  QVERIFY2(r.recipients.isEmpty(), qPrintable(r.recipients.join(u',')));
  QVERIFY2(r.warning.isEmpty(), qPrintable(r.warning));

  s.passSigningKey.clear();
  pass.init(s);
  r = pass.recipientsForEditing(QString(), store.path());
  QVERIFY2(r.state == Pass::RecipientsForEditing::State::Unsigned,
           "without a signing key the store is Unsigned");
}

/**
 * @brief With a signing key, a folder whose own .gpg-id is a link is
 *        Rejected with nothing preselected and the link named: the parent's
 *        list the walk would find was not signed for that folder.
 */
void tst_util::recipientsForEditingRefusesAFolderWhoseListIsALink() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QDir root(store.path());
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  QFile rootList(root.filePath(QStringLiteral(".gpg-id")));
  QVERIFY(rootList.open(QIODevice::WriteOnly));
  rootList.write("ABCDEF0123456789ABCDEF0123456789ABCDEF01\n");
  rootList.close();
  const QString link = root.filePath(QStringLiteral("secret/.gpg-id"));
  if (!QFile::link(rootList.fileName(), link)) {
    QSKIP("Cannot create a symbolic link here");
  }
  TestPass pass;
  AppSettings s;
  s.passStore = store.path();
  s.gpgExecutable = root.filePath(QStringLiteral("no-gpg"));
  s.passSigningKey = QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  pass.init(s);
  const auto r = pass.recipientsForEditing(
      root.filePath(QStringLiteral("secret")) + QLatin1Char('/'), store.path());
  QVERIFY2(r.state == Pass::RecipientsForEditing::State::Rejected,
           "a folder whose list is a link is Rejected");
  QVERIFY2(r.recipients.isEmpty(), qPrintable(r.recipients.join(u',')));
  QVERIFY2(r.warning.contains(link), qPrintable(r.warning));
}

/**
 * @brief Without a signing key, a list too large to read is not an empty
 * one: Rejected, with a warning, so the Users dialog does not offer to
 * write a new list over it as if there were none.
 */
void tst_util::recipientsForEditingSaysWhenAnUnsignedListCannotBeRead() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString list = QDir(store.path()).filePath(QStringLiteral(".gpg-id"));
  {
    QFile f(list);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.resize(Util::kMaxGpgIdBytes + 1));
  }
  TestPass pass;
  AppSettings s;
  s.passStore = store.path();
  pass.init(s);
  const auto r = pass.recipientsForEditing(QString(), store.path());
  QVERIFY(r.state == Pass::RecipientsForEditing::State::Rejected);
  QVERIFY(r.recipients.isEmpty());
  QVERIFY2(r.warning.contains(list), qPrintable(r.warning));

  QVERIFY(QFile::resize(list, 41));
  const auto fine = pass.recipientsForEditing(QString(), store.path());
  QVERIFY(fine.state == Pass::RecipientsForEditing::State::Unsigned);

  // A dangling link under the name is there, and cannot be read as a list.
  // Unix only: on Windows QFile::link() makes a .lnk file, a regular one.
#ifndef Q_OS_WIN
  QVERIFY(QFile::remove(list));
  if (QFile::link(QDir(store.path()).filePath(QStringLiteral("gone")), list)) {
    const auto dangling = pass.recipientsForEditing(QString(), store.path());
    QVERIFY(dangling.state == Pass::RecipientsForEditing::State::Rejected);
  }
#endif
}

/**
 * @brief A relative name with a directory part is resolved against the PATH
 *        directories only: a matching file under the current directory is
 *        not found.
 */
void tst_util::findBinaryInPathRelativePathIsNotTheCwd() {
  // A relative PATH entry ("." or "bin") is resolved against the cwd and
  // would make the file below reachable through PATH after all.
  const QStringList pathDirs = qEnvironmentVariable("PATH").split(
      QDir::listSeparator(), Qt::SkipEmptyParts);
  for (const QString &dir : pathDirs) {
    if (!QDir::isAbsolutePath(dir)) {
      QSKIP("PATH has a relative entry, which is searched relative to the cwd");
    }
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString sub = QStringLiteral("qtpass-sub-") +
                      QUuid::createUuid().toString(QUuid::WithoutBraces);
  QVERIFY(QDir(tmp.path()).mkpath(sub));
  const QString relative = sub + QStringLiteral("/tool");
  {
    QFile f(QDir(tmp.path()).filePath(relative));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nexit 0\n");
  }
  QVERIFY(QFile::setPermissions(QDir(tmp.path()).filePath(relative),
                                QFile::ReadOwner | QFile::WriteOwner |
                                    QFile::ExeOwner));
  const QString previousCwd = QDir::currentPath();
  const auto restore =
      qScopeGuard([previousCwd] { QDir::setCurrent(previousCwd); });
  QVERIFY(QDir::setCurrent(tmp.path()));
  QVERIFY2(QFileInfo(relative).exists(), "the file is right under the cwd");
  QVERIFY2(Util::findBinaryInPath(relative).isEmpty(),
           "a relative path is looked up in PATH, never in the cwd");
}

/**
 * @brief A WSL-routed executable whose launcher cannot be started does not
 *        validate the configuration, however the store looks; a plain
 *        executable that exists does.
 */
void tst_util::configIsValidWslLauncherThatCannotRunIsInvalid() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QFile gpgId(QDir(tmp.path()).filePath(QStringLiteral(".gpg-id")));
  QVERIFY(gpgId.open(QIODevice::WriteOnly));
  gpgId.write("alice@example.com\n");
  gpgId.close();
  AppSettings s;
  s.passStore = tmp.path();
  s.usePass = false;
  s.gpgExecutable =
      QStringLiteral("\"%1\" gpg")
          .arg(QDir(tmp.path()).filePath(QStringLiteral("wsl.exe")));
  QVERIFY2(!Util::configIsValid(s),
           "a WSL launcher that does not run validates nothing");
  s.gpgExecutable = QCoreApplication::applicationFilePath();
  QVERIFY2(Util::configIsValid(s), "an existing executable validates");
}

/**
 * @brief Replacing a name that is a directory fails closed with the replace
 *        message, leaves the directory alone and no staged temporary behind;
 *        a name the file system cannot take fails with the write message.
 */
void tst_util::writeFileReplacingCannotReplaceADirectory() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QDir root(tmp.path());
  const QString dir = root.filePath(QStringLiteral("folder"));
  QVERIFY(root.mkpath(QStringLiteral("folder")));
  QString error;
  QVERIFY2(!Util::writeFileReplacing(dir, "x", true, &error),
           "a directory cannot be replaced by a file");
  QVERIFY2(error.contains(QStringLiteral("Failed to replace")),
           qPrintable(error));
  QVERIFY2(error.contains(dir), qPrintable(error));
  QVERIFY2(QFileInfo(dir).isDir(), "the directory is left alone");
  QCOMPARE(root.entryList({QStringLiteral(".qtpass-*.tmp")},
                          QDir::Files | QDir::Hidden)
               .size(),
           0);

  // A name the file system refuses (longer than NAME_MAX): the staged
  // temporary next to it is fine, the final link is not, and nothing under
  // that name exists to report as taken.
  const QString tooLong = root.filePath(QString(300, u'n'));
  error.clear();
  QVERIFY2(!Util::writeFileReplacing(tooLong, "x", false, &error),
           "a name longer than NAME_MAX cannot be written");
  QVERIFY2(error.contains(QStringLiteral("Failed to write")),
           qPrintable(error));
  QVERIFY2(!QFileInfo::exists(tooLong), "nothing is left under that name");
  QCOMPARE(root.entryList({QStringLiteral(".qtpass-*.tmp")},
                          QDir::Files | QDir::Hidden)
               .size(),
           0);
}

/**
 * @brief removeTree reports false, and says which entries stayed, when a
 *        file and a link inside cannot be unlinked; it removes the tree once
 *        the folder is writable again.
 */
void tst_util::removeTreeReportsWhatItCannotRemove() {
#ifdef Q_OS_WIN
  QSKIP("a read-only folder does not block unlinking on Windows");
#else
  if (::geteuid() == 0) {
    QSKIP("root unlinks from a read-only folder");
  }
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QString folder = root.filePath(QStringLiteral("folder"));
  QVERIFY(root.mkpath(QStringLiteral("folder")));
  const QString entry = QDir(folder).filePath(QStringLiteral("a.gpg"));
  {
    QFile f(entry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  // Read-only, so the retry that grants write access runs and still fails.
  QVERIFY(QFile::setPermissions(entry, QFile::ReadOwner));
  QVERIFY(QFile::link(outsideDir.path(),
                      QDir(folder).filePath(QStringLiteral("link"))));
  const QFile::Permissions writable = QFile::permissions(folder);
  const auto restore = qScopeGuard(
      [folder, writable] { QFile::setPermissions(folder, writable); });
  QVERIFY(QFile::setPermissions(folder, QFile::ReadOwner | QFile::ExeOwner));
  {
    // A file system that does not enforce the mode (some container and
    // network mounts) would let removeTree succeed; nothing to test then.
    QFile probe(QDir(folder).filePath(QStringLiteral("probe")));
    if (probe.open(QIODevice::WriteOnly)) {
      probe.close();
      QSKIP("this file system does not enforce a read-only folder");
    }
  }

  QTest::ignoreMessage(QtWarningMsg,
                       QRegularExpression("Could not remove .*a\\.gpg"));
  QTest::ignoreMessage(QtWarningMsg,
                       QRegularExpression("Could not remove link .*link"));
  QVERIFY2(!Util::removeTree(folder), "a tree that stays is not removed");
  QVERIFY2(QFileInfo::exists(entry), "the unremovable file stays");
  QVERIFY2(QFile::permissions(entry).testFlag(QFile::WriteOwner),
           "the retry gave the read-only file write access before failing");
  QVERIFY2(QFileInfo(QDir(folder).filePath(QStringLiteral("link"))).isSymLink(),
           "the unremovable link stays");

  QVERIFY(QFile::setPermissions(folder, writable));
  QVERIFY2(Util::removeTree(folder), "a writable folder is removed");
  QVERIFY2(!QFileInfo::exists(folder), "nothing of the tree is left");
  QVERIFY2(QDir(outsideDir.path()).exists(), "the link's target stays");
#endif
}

/**
 * @brief safe.bareRepository=explicit goes in at the next free GIT_CONFIG
 *        index; a user's entries stay, an explicit last entry is kept, a
 *        weaker one is overridden, and a malformed count starts afresh (scan
 *        finding ANT-2026-HJOPH9D4).
 */
void tst_util::requireExplicitBareRepository_data() {
  QTest::addColumn<QStringList>("before"); // count, then key=value pairs
  QTest::addColumn<QStringList>("after");
  QTest::newRow("none") << QStringList{}
                        << QStringList{"1", "safe.bareRepository=explicit"};
  QTest::newRow("user's own entries kept")
      << QStringList{"2", "user.name=A", "core.pager=less"}
      << QStringList{"3", "user.name=A", "core.pager=less",
                     "safe.bareRepository=explicit"};
  QTest::newRow("already explicit")
      << QStringList{"1", "safe.bareRepository=explicit"}
      << QStringList{"1", "safe.bareRepository=explicit"};
  QTest::newRow("explicit in another case")
      << QStringList{"1", "Safe.BareRepository=Explicit"}
      << QStringList{"1", "Safe.BareRepository=Explicit"};
  QTest::newRow("weaker value overridden")
      << QStringList{"1", "safe.bareRepository=all"}
      << QStringList{"2", "safe.bareRepository=all",
                     "safe.bareRepository=explicit"};
  QTest::newRow("explicit, then weaker")
      << QStringList{"2", "safe.bareRepository=explicit",
                     "safe.bareRepository=all"}
      << QStringList{"3", "safe.bareRepository=explicit",
                     "safe.bareRepository=all", "safe.bareRepository=explicit"};
  QTest::newRow("malformed count")
      << QStringList{"two"} << QStringList{"1", "safe.bareRepository=explicit"};
}

void tst_util::requireExplicitBareRepository() {
  QFETCH(QStringList, before);
  QFETCH(QStringList, after);
  QProcessEnvironment env;
  if (!before.isEmpty()) {
    env.insert(QStringLiteral("GIT_CONFIG_COUNT"), before.first());
    for (int i = 1; i < before.size(); ++i) {
      const QStringList kv = before.at(i).split(QLatin1Char('='));
      env.insert(QStringLiteral("GIT_CONFIG_KEY_%1").arg(i - 1), kv.at(0));
      env.insert(QStringLiteral("GIT_CONFIG_VALUE_%1").arg(i - 1), kv.at(1));
    }
  }
  Util::requireExplicitBareRepository(env);
  QStringList got{env.value(QStringLiteral("GIT_CONFIG_COUNT"))};
  for (int i = 0; i < got.first().toInt(); ++i) {
    got << env.value(QStringLiteral("GIT_CONFIG_KEY_%1").arg(i)) +
               QLatin1Char('=') +
               env.value(QStringLiteral("GIT_CONFIG_VALUE_%1").arg(i));
  }
  QCOMPARE(got, after);
}

/**
 * @brief git reads GIT_CONFIG_PARAMETERS after the numbered entries, so a
 *        safe.bareRepository there is followed by explicit; parameters that
 *        do not name it are left alone.
 */
void tst_util::requireExplicitBareRepositoryFollowsGitConfigParameters() {
  const auto after = [](const QString &parameters) {
    QProcessEnvironment env;
    env.insert(QStringLiteral("GIT_CONFIG_PARAMETERS"), parameters);
    Util::requireExplicitBareRepository(env);
    Util::requireExplicitBareRepository(env); // repeated: nothing piles up
    return env.value(QStringLiteral("GIT_CONFIG_PARAMETERS"));
  };
  const QString appended = QStringLiteral(" 'safe.bareRepository=explicit'");
  // Both quoting forms git writes, and the key in another case.
  for (const QString &weaker :
       {QStringLiteral("'safe.bareRepository'='all'"),
        QStringLiteral("'safe.bareRepository=all'"),
        QStringLiteral("'SAFE.BAREREPOSITORY'='all' 'core.pager'='less'")}) {
    QCOMPARE(after(weaker), weaker + appended);
  }
  // A value that merely ends like the explicit entry is another key's.
  const QString spoofed =
      QStringLiteral("'safe.bareRepository'='all' "
                     "'qtpass.note'='safe.bareRepository=explicit'");
  QCOMPARE(after(spoofed), spoofed + appended);
  // Forms a parser could miss (an implicit boolean after it, blanks around
  // an old-style key) still get the explicit entry last.
  for (const QString &unparsed :
       {QStringLiteral("'safe.bareRepository'='all' 'core.filemode'="),
        QStringLiteral("' safe.bareRepository =all'")}) {
    QCOMPARE(after(unparsed), unparsed + appended);
  }
  // Already ending in the explicit entry, or not naming the key.
  for (const QString &kept : {QStringLiteral("'safe.bareRepository=explicit'"),
                              QStringLiteral("'safe.bareRepository'='all' "
                                             "'safe.bareRepository=explicit'"),
                              QStringLiteral("'core.pager=less'")}) {
    QCOMPARE(after(kept), kept);
  }
}

/**
 * @brief A name starting with ':' is a name in the folder, not a Qt resource
 *        path left unjoined (scan finding ANT-2026-70DZK0Q9); a plain name is
 *        joined and an absolute path stays as QDir::filePath() leaves it.
 */
void tst_util::joinPathTakesAColonNameForAName() {
  QCOMPARE(Util::joinPath(QStringLiteral("/store"), QStringLiteral(":team/db")),
           QStringLiteral("/store/:team/db"));
  QCOMPARE(Util::joinPath(QStringLiteral("/store/"), QStringLiteral(":x")),
           QStringLiteral("/store/:x"));
  QCOMPARE(Util::joinPath(QStringLiteral("/store"), QStringLiteral("team/db")),
           QStringLiteral("/store/team/db"));
  QCOMPARE(Util::joinPath(QStringLiteral("/store"), QStringLiteral("/abs/x")),
           QStringLiteral("/abs/x"));
}

/**
 * @brief A file under a folder whose name starts with ':' is in the store
 *        and is read, not refused as a resource path (follow-up to scan
 *        finding ANT-2026-70DZK0Q9).
 */
void tst_util::readsAColonNamedFileInTheStore() {
  QVERIFY(!Util::isAbsoluteFsPath(QStringLiteral(":team/.gpg-id")));
  QVERIFY(Util::isAbsoluteFsPath(QDir::rootPath()));
#ifdef Q_OS_WIN
  QSKIP("Windows does not allow ':' in a file or directory name");
#endif
  QTemporaryDir store;
  QVERIFY(store.isValid());
  // Absolute: QDir would take ":team" alone for a resource path.
  QVERIFY(QDir().mkpath(store.path() + QStringLiteral("/:team")));
  const QString list = store.path() + QStringLiteral("/:team/.gpg-id");
  {
    QFile f(list);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("ALICE\n") > 0);
  }
  QCOMPARE(Util::readRegularFileInStore(store.path(), list, 1024),
           std::optional<QByteArray>(QByteArrayLiteral("ALICE\n")));
}

/**
 * @brief With no signing key set, the one exported for pass stays in the
 *        environment pass runs in: removing it turned pass's own list check
 *        off (scan finding ANT-2026-3RLKFIL7).
 */
void tst_util::updateEnvKeepsAnExportedSigningKey() {
  // PASSWORD_STORE_SIGNING_KEY as exported for pass, put back after.
  const QByteArray was = qgetenv("PASSWORD_STORE_SIGNING_KEY");
  const bool had = qEnvironmentVariableIsSet("PASSWORD_STORE_SIGNING_KEY");
  const auto restore = qScopeGuard([was, had] {
    if (had) {
      qputenv("PASSWORD_STORE_SIGNING_KEY", was);
    } else {
      qunsetenv("PASSWORD_STORE_SIGNING_KEY");
    }
  });
  qputenv("PASSWORD_STORE_SIGNING_KEY", "EXPORTEDKEY");
  TestPass pass;
  QTemporaryDir tmpDir;
  QVERIFY(tmpDir.isValid());
  PassStoreGuard storeGuard(QtPassSettings::getPassStore());
  QtPassSettings::setPassStore(tmpDir.path());
  AppSettings s = QtPassSettings::load();
  s.passSigningKey.clear();
  pass.init(s);
  pass.updateEnv();
  QCOMPARE(
      pass.environment().value(QStringLiteral("PASSWORD_STORE_SIGNING_KEY")),
      QStringLiteral("EXPORTEDKEY"));
  // A key set in QtPass wins.
  s.passSigningKey = QStringLiteral("OWNKEY");
  pass.init(s);
  pass.updateEnv();
  QCOMPARE(
      pass.environment().value(QStringLiteral("PASSWORD_STORE_SIGNING_KEY")),
      QStringLiteral("OWNKEY"));
}

QTEST_MAIN(tst_util)
#include "tst_util.moc"
