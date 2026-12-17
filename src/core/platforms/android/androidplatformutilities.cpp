// Modified for Meta Engineering GIS by Sungsan on 2026-08-07.
// Modified for Meta Engineering GIS by Sungsan on 2026-08-11.
/***************************************************************************
                            androidplatformutilities.cpp  -  utilities for qfield

                              -------------------
              begin                : February 2016
              copyright            : (C) 2016 by Matthias Kuhn
              email                : matthias@opengis.ch
 ***************************************************************************/

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "androidplatformutilities.h"
#include "androidprojectopenrequests.h"
#include "androidprojectsource.h"
#include "androidresourcesource.h"
#include "androidviewstatus.h"
#include "appinterface.h"
#include "sungsansurveybridge.h"
#include "fileutils.h"
#include "qfield.h"
#include "qfield_android.h"
#include "qfieldcloudconnection.h"

#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/private/qandroidextras_p.h>

inline QJniObject qtAndroidContext()
{
  return QJniObject( QCoreApplication::instance()->nativeInterface<QNativeInterface::QAndroidApplication>()->context() );
}

inline int qtAndroidSkdVersion()
{
  return QCoreApplication::instance()->nativeInterface<QNativeInterface::QAndroidApplication>()->sdkVersion();
}

inline void runOnAndroidMainThread( const std::function<void()> &runnable )
{
  QCoreApplication::instance()->nativeInterface<QNativeInterface::QAndroidApplication>()->runOnAndroidMainThread( [runnable]() {
    runnable();
    return QVariant();
  } );
}

#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGlobalStatic>
#include <QHash>
#include <QMap>
#include <QMimeDatabase>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QThread>
#include <QTimer>
#include <qgsfileutils.h>
#include <qgsproject.h>

#include <android/bitmap.h>
#include <android/log.h>
#include <jni.h>

#define GLUE_HELPER( u, v, w, x, y, z ) u##v##w##x##y##z
#define JNI_FUNCTION_NAME( package_name, class_name, function_name ) GLUE_HELPER( Java_, package_name, _, class_name, _, function_name )

AndroidPlatformUtilities::AndroidPlatformUtilities()
  : mActivity( qtAndroidContext() )
  , mSystemGenericDataLocation( QStandardPaths::writableLocation( QStandardPaths::AppDataLocation ) + QStringLiteral( "/share" ) )
{
}

PlatformUtilities::Capabilities AndroidPlatformUtilities::capabilities() const
{
  PlatformUtilities::Capabilities capabilities = Capabilities() | NativeCamera | AdjustBrightness | CustomImport | CustomExport | CustomSend | FilePicker | VolumeKeys | UpdateProjectFromArchive | PositioningService;
#if WITH_SENTRY
  capabilities |= SentryFramework;
#endif
  return capabilities;
}

void AndroidPlatformUtilities::afterUpdate()
{
  // Copy data away from the virtual path `assets:/` to a path accessible also for non-qt-based libs

  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        const QString message = qfield::isSungsanBuild
                                  ? QStringLiteral( "메타이엔지 모바일 GIS 설치를 마무리하고 있습니다. 잠시만 기다려 주세요." )
                                  : QObject::tr( "Please wait while QField installation finalizes." );
        QJniObject messageJni = QJniObject::fromString( message );
        activity.callMethod<void>( "showBlockingProgressDialog", "(Ljava/lang/String;)V", messageJni.object<jstring>() );
      }
    } );
  }

  FileUtils::copyRecursively( QStringLiteral( "assets:/" ), mSystemGenericDataLocation );

  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "dismissBlockingProgressDialog" );
      }
    } );
  }
}

QString AndroidPlatformUtilities::systemSharedDataLocation() const
{
  return mSystemGenericDataLocation;
}

bool AndroidPlatformUtilities::hasQgsProject() const
{
  return !getIntentExtra( "QGS_PROJECT" ).isEmpty();
}

void AndroidPlatformUtilities::loadQgsProject() const
{
  if ( mActivity.isValid() && hasQgsProject() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "processProjectIntent" );
      }
    } );
  }
}

bool AndroidPlatformUtilities::hasQfAction() const
{
  return !getIntentExtra( "QF_ACTION" ).isEmpty();
}

void AndroidPlatformUtilities::executeQfAction() const
{
  if ( mActivity.isValid() && hasQfAction() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "processQFieldIntent" );
      }
    } );
  }
}

QStringList AndroidPlatformUtilities::appDataDirs() const
{
  const QString dataDirs = getIntentExtra( "QFIELD_APP_DATA_DIRS" );
  return ( !dataDirs.isEmpty() ? dataDirs.split( "--;--" ) : QStringList() );
}

QString AndroidPlatformUtilities::applicationDirectory() const
{
  if ( mActivity.isValid() )
  {
    QJniObject rootDirs = mActivity.callObjectMethod<jstring>( "getApplicationDirectory" );
    if ( rootDirs.isValid() )
    {
      return rootDirs.toString();
    }
  }

  return QString();
}

QStringList AndroidPlatformUtilities::additionalApplicationDirectories() const
{
  if ( mActivity.isValid() )
  {
    QJniObject rootDirs = mActivity.callObjectMethod<jstring>( "getAdditionalApplicationDirectories" );
    if ( rootDirs.isValid() )
    {
      return rootDirs.toString().split( "--;--" );
    }
  }

  return QStringList();
}

QStringList AndroidPlatformUtilities::rootDirectories() const
{
  if ( mActivity.isValid() )
  {
    QJniObject rootDirs = mActivity.callObjectMethod<jstring>( "getRootDirectories" );
    if ( rootDirs.isValid() )
    {
      return rootDirs.toString().split( "--;--" );
    }
  }

  return QStringList();
}

void AndroidPlatformUtilities::importProjectFolder() const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "triggerImportProjectFolder" );
      }
    } );
  }
}

void AndroidPlatformUtilities::importProjectArchive() const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "triggerImportProjectArchive" );
      }
    } );
  }
}

void AndroidPlatformUtilities::importDatasets() const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "triggerImportDatasets" );
      }
    } );
  }
}

void AndroidPlatformUtilities::importLandStarPoints() const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "triggerImportLandStarPoints" );
      }
    } );
  }
}

void AndroidPlatformUtilities::updateProjectFromArchive( const QString &projectPath ) const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [projectPath] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject projectPathJni = QJniObject::fromString( projectPath );
        activity.callMethod<void>( "triggerUpdateProjectFromArchive", "(Ljava/lang/String;)V", projectPathJni.object<jstring>() );
      }
    } );
  }
}

void AndroidPlatformUtilities::sendDatasetTo( const QString &path ) const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [path] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QStringList paths = QStringList() << path;
        const QSet<QString> files = QgsFileUtils::sidecarFilesForPath( path );
        for ( const QString &file : files )
        {
          paths << file;
        }
        QJniObject pathsJni = QJniObject::fromString( paths.join( "--;--" ) );
        activity.callMethod<void>( "sendDatasetTo", "(Ljava/lang/String;)V", pathsJni.object<jstring>() );
      }
    } );
  }
}

void AndroidPlatformUtilities::exportDatasetTo( const QString &path ) const
{
  if ( path.trimmed().isEmpty() )
  {
    return;
  }

  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [path] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QStringList paths = QStringList() << path;
        const QSet<QString> files = QgsFileUtils::sidecarFilesForPath( path );
        for ( const QString &file : files )
        {
          paths << file;
        }
        QJniObject pathsJni = QJniObject::fromString( paths.join( "--;--" ) );
        activity.callMethod<void>( "exportToFolder", "(Ljava/lang/String;)V", pathsJni.object<jstring>() );
      }
    } );
  }
}

void AndroidPlatformUtilities::removeDataset( const QString &path ) const
{
  bool allowed = false;
  const QStringList allowedDirectories = QStringList() << applicationDirectory() << additionalApplicationDirectories();
  for ( const QString &directory : allowedDirectories )
  {
    if ( path.startsWith( directory ) )
    {
      allowed = true;
      break;
    }
  }
  if ( allowed )
  {
    if ( mActivity.isValid() )
    {
      runOnAndroidMainThread( [path] {
        auto activity = qtAndroidContext();
        if ( activity.isValid() )
        {
          QJniObject pathJni = QJniObject::fromString( path );
          activity.callMethod<void>( "removeDataset", "(Ljava/lang/String;)V", pathJni.object<jstring>() );
        }
      } );
    }
  }
}

void AndroidPlatformUtilities::exportFolderTo( const QString &path ) const
{
  if ( path.trimmed().isEmpty() )
  {
    return;
  }

  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [path] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject pathJni = QJniObject::fromString( path );
        activity.callMethod<void>( "exportToFolder", "(Ljava/lang/String;)V", pathJni.object<jstring>() );
      }
    } );
  }
}

void AndroidPlatformUtilities::sendCompressedFolderTo( const QString &path ) const
{
  if ( mActivity.isValid() )
  {
    QString photoSettings;
    QString projectFile;
    QgsProject *project = QgsProject::instance();
    if ( qfield::isSungsanBuild && project && !project->fileName().isEmpty() )
    {
      const QFileInfo file( project->fileName() );
      const QString suffix = file.suffix().toLower();
      const auto sourceVersion = project->lastSaveVersion();
      const bool fieldTemplate = project->readEntry( QStringLiteral( "MetaEngiMobileGIS" ), QStringLiteral( "/template" ) ) == QStringLiteral( "field-landstar" );
      if ( ( suffix == QStringLiteral( "qgz" ) || suffix == QStringLiteral( "qgs" ) ) && file.canonicalPath() == QFileInfo( path ).canonicalFilePath()
           && !sourceVersion.isNull() && ( fieldTemplate || sourceVersion.majorVersion() < Qgis::version().section( '.', 0, 0 ).toInt() ) )
      {
        projectFile = file.canonicalFilePath();
        photoSettings = SungsanSurveyBridge::returnPhotoSettings( project );
        if ( fieldTemplate && photoSettings.isEmpty() )
          photoSettings = QStringLiteral( "<photoExport sourcesOnly=\"1\"/>" );
      }
    }
    runOnAndroidMainThread( [path, projectFile, photoSettings] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject pathJni = QJniObject::fromString( path );
        if ( photoSettings.isEmpty() )
        {
          activity.callMethod<void>( "sendCompressedFolderTo", "(Ljava/lang/String;)V", pathJni.object<jstring>() );
        }
        else
        {
          const auto fileJni = QJniObject::fromString( projectFile );
          const auto settingsJni = QJniObject::fromString( photoSettings );
          activity.callMethod<void>( "sendCompressedFolderTo", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", pathJni.object<jstring>(), fileJni.object<jstring>(), settingsJni.object<jstring>() );
        }
      }
    } );
  }
}

void AndroidPlatformUtilities::removeFolder( const QString &path ) const
{
  bool allowed = false;
  const QStringList allowedDirectories = QStringList() << applicationDirectory() << additionalApplicationDirectories();
  for ( const QString &directory : allowedDirectories )
  {
    if ( path.startsWith( directory ) )
    {
      allowed = true;
      break;
    }
  }
  if ( allowed )
  {
    if ( mActivity.isValid() )
    {
      runOnAndroidMainThread( [path] {
        auto activity = qtAndroidContext();
        if ( activity.isValid() )
        {
          QJniObject pathJni = QJniObject::fromString( path );
          activity.callMethod<void>( "removeProjectFolder", "(Ljava/lang/String;)V", pathJni.object<jstring>() );
        }
      } );
    }
  }
}

QString AndroidPlatformUtilities::getIntentExtra( const QString &extra, QJniObject extras ) const
{
  if ( extras == nullptr )
  {
    extras = getNativeExtras();
  }
  if ( extras.isValid() )
  {
    QJniObject extraJni = QJniObject::fromString( extra );
    extraJni = extras.callObjectMethod( "getString", "(Ljava/lang/String;)Ljava/lang/String;", extraJni.object<jstring>() );
    if ( extraJni.isValid() )
    {
      return extraJni.toString();
    }
  }
  return QString();
}

QJniObject AndroidPlatformUtilities::getNativeIntent() const
{
  if ( mActivity.isValid() )
  {
    QJniObject intent = mActivity.callObjectMethod( "getIntent", "()Landroid/content/Intent;" );
    return intent;
  }
  return nullptr;
}

QJniObject AndroidPlatformUtilities::getNativeExtras() const
{
  QJniObject intent = getNativeIntent();
  if ( intent.isValid() )
  {
    QJniObject extras = intent.callObjectMethod( "getExtras", "()Landroid/os/Bundle;" );

    return extras;
  }
  return nullptr;
}

ResourceSource *AndroidPlatformUtilities::processCameraActivity( const QString &prefix, const QString &filePath, const QString &suffix, bool isVideo, QObject *parent )
{
  if ( !checkCameraPermissions() )
    return nullptr;

  const QFileInfo destinationInfo( prefix + filePath );
  const QDir prefixDir( prefix );
  prefixDir.mkpath( destinationInfo.absolutePath() );

  AndroidResourceSource *resourceSource = nullptr;
  if ( mActivity.isValid() )
  {
    resourceSource = new AndroidResourceSource( prefix, parent );

    runOnAndroidMainThread( [prefix, filePath, suffix, isVideo] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject prefixJni = QJniObject::fromString( prefix );
        QJniObject filePathJni = QJniObject::fromString( filePath );
        QJniObject suffixJni = QJniObject::fromString( suffix );

        QSettings().setValue( QStringLiteral( "QField/nativeCameraLaunched" ), true );
        activity.callMethod<void>( "getCameraResource", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Z)V",
                                   prefixJni.object<jstring>(),
                                   filePathJni.object<jstring>(),
                                   suffixJni.object<jstring>(),
                                   isVideo );
      }
    } );
  }
  return resourceSource;
}

ResourceSource *AndroidPlatformUtilities::getCameraPicture( const QString &prefix, const QString &pictureFilePath, const QString &suffix, QObject *parent )
{
  return processCameraActivity( prefix, pictureFilePath, suffix, false, parent );
}

ResourceSource *AndroidPlatformUtilities::getCameraVideo( const QString &prefix, const QString &videoFilePath, const QString &suffix, QObject *parent )
{
  return processCameraActivity( prefix, videoFilePath, suffix, true, parent );
}

bool AndroidPlatformUtilities::publishImageToGallery( const QString &imagePath, const QString &displayName ) const
{
  if ( imagePath.trimmed().isEmpty() || displayName.trimmed().isEmpty() || !mActivity.isValid()
       || !FileUtils::isWithinProjectDirectory( imagePath ) )
  {
    return false;
  }

  // Android 10+ lets an app publish its own MediaStore image without a broad
  // storage permission. The single supported legacy level (API 28) still
  // requires WRITE_EXTERNAL_STORAGE at runtime.
  if ( qtAndroidSkdVersion() < 29
       && !checkAndAcquirePermissions( { QStringLiteral( "android.permission.WRITE_EXTERNAL_STORAGE" ) } ) )
  {
    return false;
  }

  runOnAndroidMainThread( [imagePath, displayName] {
    auto activity = qtAndroidContext();
    if ( activity.isValid() )
    {
      const QJniObject imagePathJni = QJniObject::fromString( imagePath );
      const QJniObject displayNameJni = QJniObject::fromString( displayName );
      activity.callMethod<void>( "publishImageToGallery", "(Ljava/lang/String;Ljava/lang/String;)V",
                                 imagePathJni.object<jstring>(), displayNameJni.object<jstring>() );
    }
  } );
  return true;
}

ResourceSource *AndroidPlatformUtilities::processGalleryActivity( const QString &prefix, const QString &filePath, const QString &mimeType, QObject *parent )
{
  const QFileInfo destinationInfo( prefix + filePath );
  const QDir prefixDir( prefix );
  prefixDir.mkpath( destinationInfo.absolutePath() );

  AndroidResourceSource *resourceSource = nullptr;
  if ( mActivity.isValid() )
  {
    resourceSource = new AndroidResourceSource( prefix, parent );

    runOnAndroidMainThread( [prefix, filePath, mimeType] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject prefixJni = QJniObject::fromString( prefix );
        QJniObject filePathJni = QJniObject::fromString( filePath );
        QJniObject mimeTypeJni = QJniObject::fromString( mimeType );

        QSettings().setValue( QStringLiteral( "QField/nativeCameraLaunched" ), true );
        activity.callMethod<void>( "getGalleryResource", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
                                   prefixJni.object<jstring>(),
                                   filePathJni.object<jstring>(),
                                   mimeTypeJni.object<jstring>() );
      }
    } );
  }
  return resourceSource;
}

ResourceSource *AndroidPlatformUtilities::getGalleryPicture( const QString &prefix, const QString &pictureFilePath, QObject *parent )
{
  return processGalleryActivity( prefix, pictureFilePath, QStringLiteral( "image/*" ), parent );
}

ResourceSource *AndroidPlatformUtilities::getGalleryVideo( const QString &prefix, const QString &videoFilePath, QObject *parent )
{
  return processGalleryActivity( prefix, videoFilePath, QStringLiteral( "video/*" ), parent );
}

ResourceSource *AndroidPlatformUtilities::getFile( const QString &prefix, const QString &filePath, const QString &mimeType, QObject *parent )
{
  const QFileInfo destinationInfo( prefix + filePath );
  const QDir prefixDir( prefix );
  prefixDir.mkpath( destinationInfo.absolutePath() );

  AndroidResourceSource *resourceSource = nullptr;
  if ( mActivity.isValid() )
  {
    resourceSource = new AndroidResourceSource( prefix, parent );

    runOnAndroidMainThread( [prefix, filePath, mimeType] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject prefixJni = QJniObject::fromString( prefix );
        QJniObject filePathJni = QJniObject::fromString( filePath );
        QJniObject mimeTypeJni = QJniObject::fromString( mimeType );

        activity.callMethod<void>( "getFilePickerResource", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
                                   prefixJni.object<jstring>(),
                                   filePathJni.object<jstring>(),
                                   mimeTypeJni.object<jstring>() );
      }
    } );
  }
  return resourceSource;
}

ViewStatus *AndroidPlatformUtilities::open( const QString &filePath, bool isEditing, QObject *parent )
{
  if ( QFileInfo( filePath ).isDir() )
    return nullptr;

  QMimeDatabase db;
  const QString mimeType = db.mimeTypeForFile( filePath ).name();

  AndroidViewStatus *viewStatus = nullptr;
  if ( mActivity.isValid() )
  {
    if ( parent )
    {
      viewStatus = new AndroidViewStatus( parent );
    }

    runOnAndroidMainThread( [filePath, mimeType, isEditing] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject filePathJni = QJniObject::fromString( filePath );
        QJniObject mimeTypeJni = QJniObject::fromString( mimeType );

        QSettings().setValue( QStringLiteral( "QField/nativeCameraLaunched" ), true );
        activity.callMethod<void>( "openResource", "(Ljava/lang/String;Ljava/lang/String;Z)V",
                                   filePathJni.object<jstring>(),
                                   mimeTypeJni.object<jstring>(),
                                   isEditing );
      }
    } );
  }
  return viewStatus;
}

void AndroidPlatformUtilities::requestStoragePermission() const
{
  if ( !QSettings().value( QStringLiteral( "QField/storagePermissionChecked" ), false ).toBool() )
  {
    QStringList permissions;
    permissions << "android.permission.READ_EXTERNAL_STORAGE"
                << "android.permission.WRITE_EXTERNAL_STORAGE"
                << "android.permission.ACCESS_MEDIA_LOCATION";

    checkAndAcquirePermissions( permissions, true );
    QSettings().setValue( QStringLiteral( "QField/storagePermissionChecked" ), true );
  }
}

bool AndroidPlatformUtilities::checkPositioningPermissions() const
{
  // First check for coarse permissions. If the user configured QField to only get coarse permissions
  // it's his wish and we just let it be.
  auto r = QtAndroidPrivate::checkPermission( "android.permission.ACCESS_COARSE_LOCATION" ).result();
  if ( r == QtAndroidPrivate::Denied )
  {
    return checkAndAcquirePermissions( { QStringLiteral( "android.permission.ACCESS_FINE_LOCATION" ) } );
  }
  return true;
}

bool AndroidPlatformUtilities::checkCameraPermissions() const
{
  return checkAndAcquirePermissions( { QStringLiteral( "android.permission.CAMERA" ) } );
}

bool AndroidPlatformUtilities::checkMicrophonePermissions() const
{
  // Sungsan field builds do not record audio. Keep the inherited API surface,
  // but never prompt for a microphone permission that is not declared in the
  // hardened Android manifest.
  return false;
}

bool AndroidPlatformUtilities::checkAndAcquirePermissions( QStringList permissions, bool forceAsk ) const
{
  if ( !forceAsk )
  {
    permissions.erase( std::remove_if( permissions.begin(), permissions.end(),
                                       []( const QString &permission ) {
                                         auto r = QtAndroidPrivate::checkPermission( permission ).result();
                                         return r != QtAndroidPrivate::Denied;
                                       } ),
                       permissions.end() );
  }

  if ( !permissions.isEmpty() )
  {
    for ( const QString &permission : permissions )
    {
      auto results = QtAndroidPrivate::requestPermission( permission ).results();
      if ( results.isEmpty() || results.at( 0 ) == QtAndroidPrivate::Denied )
      {
        if ( !forceAsk )
        {
          return false;
        }
      }
    }
  }

  return true;
}

void AndroidPlatformUtilities::setScreenLockPermission( const bool allowLock )
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [allowLock] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        QJniObject window = activity.callObjectMethod( "getWindow", "()Landroid/view/Window;" );

        if ( window.isValid() )
        {
          const int FLAG_KEEP_SCREEN_ON = 128;
          if ( !allowLock )
          {
            window.callMethod<void>( "addFlags", "(I)V", FLAG_KEEP_SCREEN_ON );
          }
          else
          {
            window.callMethod<void>( "clearFlags", "(I)V", FLAG_KEEP_SCREEN_ON );
          }
        }
      }

      QJniEnvironment env;
      if ( env->ExceptionCheck() )
      {
        env->ExceptionClear();
      }
    } );
  }
}

void AndroidPlatformUtilities::dimBrightness()
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "dimBrightness" );
      }
    } );
  }
}

void AndroidPlatformUtilities::restoreBrightness()
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "restoreBrightness" );
      }
    } );
  }
}

void AndroidPlatformUtilities::setHandleVolumeKeys( const bool handle )
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [handle] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( handle ? "takeVolumeKeys" : "releaseVolumeKeys" );
      }
    } );
  }
}

void AndroidPlatformUtilities::uploadPendingAttachments( QFieldCloudConnection *connection ) const
{
  // Request notification permission
  checkAndAcquirePermissions( { QStringLiteral( "android.permission.POST_NOTIFICATIONS" ) } );

  QTimer::singleShot( 500, [connection]() {
    if ( connection )
    {
      qInfo() << "Launching QFieldCloud service...";
      QJniObject::callStaticMethod<void>( APP_PACKAGE_PATH "/QFieldCloudService",
                                          "startQFieldCloudService",
                                          "(Landroid/content/Context;)V",
                                          qtAndroidContext().object() );
    }
  } );
}

bool AndroidPlatformUtilities::isSystemDarkTheme() const
{
  if ( mActivity.isValid() )
  {
    bool isDarkTheme = mActivity.callMethod<jboolean>( "isDarkTheme" ) == JNI_TRUE;
    return isDarkTheme;
  }
  return false;
}

void AndroidPlatformUtilities::vibrate( int milliseconds ) const
{
  if ( mActivity.isValid() )
  {
    runOnAndroidMainThread( [milliseconds] {
      auto activity = qtAndroidContext();
      if ( activity.isValid() )
      {
        activity.callMethod<void>( "vibrate", "(I)V", milliseconds );
      }
    } );
  }
}

void AndroidPlatformUtilities::requestBackgroundPositioningPermissions()
{
  checkAndAcquirePermissions( { QStringLiteral( "android.permission.ACCESS_BACKGROUND_LOCATION" ) } );
}

QString AndroidPlatformUtilities::startPositioningService() const
{
  if ( qtAndroidSkdVersion() >= 33 )
  {
    // Request notification permission
    checkAndAcquirePermissions( { QStringLiteral( "android.permission.POST_NOTIFICATIONS" ) } );
  }

  qInfo() << "Launching QField positioning service...";
  QJniObject::callStaticMethod<void>( APP_PACKAGE_PATH "/QFieldPositioningService",
                                      "startQFieldPositioningService",
                                      "(Landroid/content/Context;)V",
                                      qtAndroidContext().object() );
  return QStringLiteral( "localabstract:" APP_PACKAGE_NAME "replica" );
}

void AndroidPlatformUtilities::stopPositioningService() const
{
  qInfo() << "Terminating QField positioning service...";
  QJniObject::callStaticMethod<void>( APP_PACKAGE_PATH "/QFieldPositioningService",
                                      "stopQFieldPositioningService",
                                      "(Landroid/content/Context;)V",
                                      qtAndroidContext().object() );
}

Q_GLOBAL_STATIC( AndroidProjectOpenRequests, projectOpenRequests )

std::function<QString( const QString & )> AndroidPlatformUtilities::mobileProjectPathReader( const QString &projectPath )
{
  const QString root = QFileInfo( PlatformUtilities::instance()->applicationDirectory() ).canonicalFilePath();
  const QFileInfo project( projectPath );
  const QString dir = project.canonicalPath() + QLatin1Char( '/' );
  if ( root.isEmpty() || !dir.startsWith( root + QLatin1Char( '/' ) ) )
    return {};

  QHash<QString, QString> sources;
  if ( QFileInfo( dir + QStringLiteral( "metaengi_field.gpkg" ) ).isFile() )
  {
    const auto path = QJniObject::fromString( project.canonicalFilePath() );
    const auto pairs = QJniObject::callStaticObjectMethod( APP_PACKAGE_PATH "/FieldPhotoProject", "mobileProjectSources",
                                                        "(Ljava/lang/String;)[Ljava/lang/String;", path.object<jstring>() );
    if ( pairs.isValid() )
    {
      QJniEnvironment env;
      const auto array = pairs.object<jobjectArray>();
      const jsize count = env->GetArrayLength( array );
      for ( jsize i = 0; i + 1 < count; i += 2 )
      {
        const QString oldPath = QJniObject::fromLocalRef( env->GetObjectArrayElement( array, i ) ).toString();
        const QString bundled = QJniObject::fromLocalRef( env->GetObjectArrayElement( array, i + 1 ) ).toString();
        sources.insert( oldPath, bundled );
      }
    }
  }
  return [sources,dir]( const QString &uri ) {
    const auto split = uri.indexOf( QLatin1Char( '|' ) );
    const QString path = uri.left( split );
    QString restored = sources.value( path );
    if ( restored.isEmpty() && path.startsWith( QStringLiteral( "localized:" ) ) )
    {
      const QString absolute = QLatin1Char( '/' ) + path.mid( 10 );
      if ( absolute.startsWith( dir ) )
      {
        const QFileInfo file( absolute );
        const QString canonical = file.canonicalFilePath();
        if ( file.isFile() && canonical.startsWith( dir ) )
          restored = canonical;
      }
    }
    return restored.isEmpty() ? uri : restored + ( split < 0 ? QString() : uri.mid( split ) );
  };
}

void AndroidPlatformUtilities::startProjectOpenRequests( AppInterface *iface )
{
  QObject::connect( iface, &AppInterface::loadProjectEnded, iface, []() { projectOpenRequests()->finished(); } );
  projectOpenRequests()->start( iface, [iface]( const QString &path ) { return iface->loadFile( path ); } );
}

#ifdef __cplusplus
extern "C" {
#endif

// QFieldActivity class functions
JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, openProject )( JNIEnv *, jobject, jstring path )
{
  if ( path )
    projectOpenRequests()->enqueue( QJniObject( path ).toString() );
}

JNIEXPORT jboolean JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, clearProject )( JNIEnv *env, jobject obj )
{
  AppInterface *iface = AppInterface::instance();
  if ( !iface )
  {
    return JNI_FALSE;
  }

  bool projectClosedSafely = false;
  const auto clearCurrentProject = [iface, &projectClosedSafely]() { projectClosedSafely = iface->clearProject(); };
  if ( QThread::currentThread() == iface->thread() )
  {
    clearCurrentProject();
    return projectClosedSafely ? JNI_TRUE : JNI_FALSE;
  }

  if ( !QMetaObject::invokeMethod( iface, clearCurrentProject, Qt::BlockingQueuedConnection ) )
  {
    qCritical() << "Could not marshal Android project closing to the Qt thread";
    return JNI_FALSE;
  }
  return projectClosedSafely ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, executeAction )( JNIEnv *env, jobject obj, jstring action )
{
  if ( AppInterface::instance() )
  {
    const char *actionStr = env->GetStringUTFChars( action, NULL );
    AppInterface::instance()->executeAction( QString( actionStr ) );
    env->ReleaseStringUTFChars( action, actionStr );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, openPath )( JNIEnv *env, jobject obj, jstring path )
{
  if ( AppInterface::instance() )
  {
    const char *pathStr = env->GetStringUTFChars( path, NULL );
    emit AppInterface::instance()->openPath( QString( pathStr ) );
    env->ReleaseStringUTFChars( path, pathStr );
  }
  return;
}

#define ANDROID_VOLUME_DOWN 25
#define ANDROID_VOLUME_UP 24

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, volumeKeyDown )( JNIEnv *env, jobject obj, int volumeKeyCode )
{
  if ( AppInterface::instance() )
  {
    emit AppInterface::instance()->volumeKeyDown( volumeKeyCode == ANDROID_VOLUME_DOWN ? Qt::Key_VolumeDown : Qt::Key_VolumeUp );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, volumeKeyUp )( JNIEnv *env, jobject obj, int volumeKeyCode )
{
  if ( AppInterface::instance() )
  {
    emit AppInterface::instance()->volumeKeyUp( volumeKeyCode == ANDROID_VOLUME_DOWN ? Qt::Key_VolumeDown : Qt::Key_VolumeUp );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, resourceReceived )( JNIEnv *env, jobject obj, jstring path )
{
  if ( PlatformUtilities::instance() )
  {
    const char *pathStr = env->GetStringUTFChars( path, NULL );
    emit PlatformUtilities::instance()->resourceReceived( QString( pathStr ) );
    env->ReleaseStringUTFChars( path, pathStr );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, resourceOpened )( JNIEnv *env, jobject obj, jstring path )
{
  if ( PlatformUtilities::instance() )
  {
    const char *pathStr = env->GetStringUTFChars( path, NULL );
    emit PlatformUtilities::instance()->resourceOpened( QString( pathStr ) );
    env->ReleaseStringUTFChars( path, pathStr );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, resourceCanceled )( JNIEnv *env, jobject obj, jstring message )
{
  if ( PlatformUtilities::instance() )
  {
    const char *messageStr = env->GetStringUTFChars( message, NULL );
    emit PlatformUtilities::instance()->resourceCanceled( QString( messageStr ) );
    env->ReleaseStringUTFChars( message, messageStr );
  }
  return;
}

JNIEXPORT void JNICALL JNI_FUNCTION_NAME( APP_PACKAGE_JNI_NAME, QFieldActivity, landStarFileReceived )( JNIEnv *env, jobject obj, jstring path )
{
  if ( PlatformUtilities::instance() )
  {
    const char *pathStr = env->GetStringUTFChars( path, NULL );
    emit PlatformUtilities::instance()->landStarFileReceived( QString::fromUtf8( pathStr ) );
    env->ReleaseStringUTFChars( path, pathStr );
  }
  return;
}

#ifdef __cplusplus
}
#endif
