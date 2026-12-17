/***************************************************************************
  sungsansurveybridge.cpp
  -----------------------
  LandStar/CAD point exchange for Sungsan Mobile GIS.
 ***************************************************************************/

#include "sungsansurveybridge.h"
#include "featuremodel.h"
#include "utils/landstarpointfile.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QTextCodec>
#include <QUuid>
#include <QStringConverter>
#include <QStringDecoder>

#include <qgsattributeeditorcontainer.h>
#include <qgsattributeeditorfield.h>
#include <qgscoordinatereferencesystem.h>
#include <qgscoordinatetransform.h>
#include <qgscoordinatetransformcontext.h>
#include <qgsabstractgeometry.h>
#include <qgseditformconfig.h>
#include <qgsdefaultvalue.h>
#include <qgsexception.h>
#include <qgseditorwidgetsetup.h>
#include <qgsexpression.h>
#include <qgsfeature.h>
#include <qgsfeaturerequest.h>
#include <qgsfield.h>
#include <qgsgeometry.h>
#include <qgsmaplayer.h>
#include <qgspoint.h>
#include <qgsproject.h>
#include <qgsvectordataprovider.h>
#include <qgsvectorlayer.h>
#include <qgsvertexid.h>
#include <qgswkbtypes.h>
#include <qgsxmlutils.h>

namespace
{
  using LandStarPointFile::normalized;

  // Older Android releases stored some values as "images/..." even when the
  // field was configured to store filenames relative to photos/<category>.
  // The PC wrapper evaluates this expression for each feature it displays.
  void configureManagedPhotoRoot( QVariantMap &options, const QString &field )
  {
    const QString root = options.value( QStringLiteral( "DefaultRoot" ) ).toString();
    if ( root.isEmpty() || !QDir::isRelativePath( root ) || root.contains( QLatin1Char( ':' ) )
         || !options.value( QStringLiteral( "StorageType" ) ).toString().isEmpty() )
      return;

    const QString stableRoot = QStringLiteral( "@project_home || '/' || " ) + QgsExpression::quotedString( root );
    const QString mixedRoot = QStringLiteral(
      "with_variable('field_gis_root', %1, with_variable('field_gis_photo', %2, "
      "CASE WHEN left(@field_gis_photo, 7) = 'images/' "
      "AND strpos(@field_gis_photo, char(92)) = 0 AND strpos(@field_gis_photo, ':') = 0 "
      "AND strpos(@field_gis_photo, '//') = 0 AND strpos('/' || @field_gis_photo || '/', '/../') = 0 "
      "AND strpos('/' || @field_gis_photo || '/', '/./') = 0 "
      "AND NOT is_file(@field_gis_root || '/' || @field_gis_photo) "
      "AND is_file(@project_home || '/' || @field_gis_photo) "
      "THEN @project_home ELSE @field_gis_root END))" ).arg( stableRoot, QgsExpression::quotedColumnRef( field ) );
    const QString modeKey = QStringLiteral( "FieldGisPhotoRootMode" );
    const QString expressionKey = QStringLiteral( "FieldGisPhotoRootExpression" );
    QVariantMap collection = options.value( QStringLiteral( "PropertyCollection" ) ).toMap();
    QVariantMap properties = collection.value( QStringLiteral( "properties" ) ).toMap();
    const QString key = QStringLiteral( "propertyRootPath" );
    const QVariantMap binding = properties.value( key ).toMap();
    const QString expression = binding.value( QStringLiteral( "expression" ) ).toString();
    const bool managed = binding.value( QStringLiteral( "active" ) ).toBool() && binding.value( QStringLiteral( "type" ) ).toInt() == 3
                         && ( expression == stableRoot || expression == mixedRoot
                              || ( options.value( modeKey ).toString() == QStringLiteral( "legacyImagesV1" )
                                   && !expression.isEmpty() && options.value( expressionKey ).toString() == expression ) );
    if ( !binding.isEmpty() && !managed )
      return;

    properties.insert( key, QVariantMap{ { QStringLiteral( "active" ), true }, { QStringLiteral( "type" ), 3 },
                                         { QStringLiteral( "expression" ), mixedRoot } } );
    collection.insert( QStringLiteral( "type" ), QStringLiteral( "collection" ) );
    collection.insert( QStringLiteral( "properties" ), properties );
    options.insert( QStringLiteral( "PropertyCollection" ), collection );
    options.insert( modeKey, QStringLiteral( "legacyImagesV1" ) );
    options.insert( expressionKey, mixedRoot );
  }

  constexpr qint64 MAX_POINT_FILE_BYTES = 25LL * 1024LL * 1024LL;
  struct LandStarMetadata
  {
    QString region;
    QString site;
    QString workDate;
    QString projectName;
    QString source = QStringLiteral( "none" );
  };

  bool matchesAnyAlias( const QString &value, const QStringList &aliases )
  {
    const QString candidate = normalized( value );
    for ( const QString &alias : aliases )
    {
      if ( candidate == normalized( alias ) )
        return true;
    }
    return false;
  }

  void setMetadataValue( QString &target, const QString &value )
  {
    const QString cleaned = value.trimmed();
    if ( target.trimmed().isEmpty() && !cleaned.isEmpty() )
      target = cleaned;
  }

  QString normalizeDateToken( const QString &rawValue )
  {
    QString value = rawValue.trimmed();
    static const QRegularExpression datePattern( QStringLiteral( "(\\d{4})[-/.]?(\\d{1,2})[-/.]?(\\d{1,2})" ) );
    const QRegularExpressionMatch match = datePattern.match( value );
    if ( !match.hasMatch() )
      return QString();
    const int year = match.captured( 1 ).toInt();
    const int month = match.captured( 2 ).toInt();
    const int day = match.captured( 3 ).toInt();
    if ( year < 2000 || year > 2100 || month < 1 || month > 12 || day < 1 || day > 31 )
      return QString();

    return QStringLiteral( "%1%2%3" )
      .arg( year, 4, 10, QLatin1Char( '0' ) )
      .arg( month, 2, 10, QLatin1Char( '0' ) )
      .arg( day, 2, 10, QLatin1Char( '0' ) );
  }

  void parseMetadataLine( const QString &line, LandStarMetadata &metadata )
  {
    QString entry = line.trimmed();
    if ( entry.isEmpty() )
      return;

    if ( entry.startsWith( QLatin1Char( '#' ) ) )
      entry = entry.mid( 1 ).trimmed();
    else if ( entry.startsWith( QStringLiteral( "//" ) ) )
      entry = entry.mid( 2 ).trimmed();

    if ( entry.isEmpty() )
      return;

    QString key;
    QString value;

    if ( entry.contains( QLatin1Char( ':' ) ) )
    {
      const int idx = entry.indexOf( QLatin1Char( ':' ) );
      key = entry.left( idx );
      value = entry.mid( idx + 1 );
    }
    else if ( entry.contains( QLatin1Char( '=' ) ) )
    {
      const int idx = entry.indexOf( QLatin1Char( '=' ) );
      key = entry.left( idx );
      value = entry.mid( idx + 1 );
    }
    else if ( entry.contains( QLatin1Char( ',' ) ) )
    {
      const int idx = entry.indexOf( QLatin1Char( ',' ) );
      key = entry.left( idx );
      value = entry.mid( idx + 1 );
    }
    else if ( entry.contains( QLatin1Char( '\t' ) ) )
    {
      const int idx = entry.indexOf( QLatin1Char( '\t' ) );
      key = entry.left( idx );
      value = entry.mid( idx + 1 );
    }

    if ( key.isEmpty() || value.isEmpty() )
      return;
    value = value.trimmed();
    if ( value.startsWith( QLatin1Char( '\"' ) ) && value.endsWith( QLatin1Char( '\"' ) ) && value.size() > 1 )
      value = value.mid( 1, value.size() - 2 );

    if ( matchesAnyAlias( key, { QStringLiteral( "작업방명" ), QStringLiteral( "작업방" ), QStringLiteral( "작업명" ), QStringLiteral( "작업명칭" ),
                               QStringLiteral( "project" ), QStringLiteral( "project_name" ), QStringLiteral( "프로젝트명" ), QStringLiteral( "작업대상" ) } ) )
    {
      setMetadataValue( metadata.projectName, value );
      metadata.source = QStringLiteral( "metadata" );
      return;
    }

    if ( matchesAnyAlias( key, { QStringLiteral( "지역" ), QStringLiteral( "지역명" ), QStringLiteral( "도" ), QStringLiteral( "도명" ),
                               QStringLiteral( "province" ), QStringLiteral( "sido" ), QStringLiteral( "region" ), QStringLiteral( "region_name" ) } ) )
    {
      setMetadataValue( metadata.region, value );
      metadata.source = QStringLiteral( "metadata" );
      return;
    }

    if ( matchesAnyAlias( key, { QStringLiteral( "현장" ), QStringLiteral( "현장명" ), QStringLiteral( "site" ), QStringLiteral( "site_name" ), QStringLiteral( "작업장" ), QStringLiteral( "작업현장" ), QStringLiteral( "포인트" ) } ) )
    {
      setMetadataValue( metadata.site, value );
      metadata.source = QStringLiteral( "metadata" );
      return;
    }

    if ( matchesAnyAlias( key, { QStringLiteral( "측량일" ), QStringLiteral( "작업일" ), QStringLiteral( "측량일자" ), QStringLiteral( "측량날짜" ),
                               QStringLiteral( "date" ), QStringLiteral( "work_date" ), QStringLiteral( "workdate" ) } ) )
    {
      const QString normalizedDate = normalizeDateToken( value );
      setMetadataValue( metadata.workDate, normalizedDate );
      metadata.source = QStringLiteral( "metadata" );
      return;
    }
  }

  LandStarMetadata detectLandStarMetadata( const QString &text, const QString &filePath )
  {
    LandStarMetadata metadata;
    const QStringList allLines = text.split( QRegularExpression( QStringLiteral( "\\r?\\n" ) ), Qt::SkipEmptyParts );
    for ( const QString &line : allLines )
    {
      parseMetadataLine( line, metadata );
      if ( !metadata.projectName.isEmpty() && !metadata.region.isEmpty() && !metadata.workDate.isEmpty() )
        break;
    }
    Q_UNUSED( filePath )
    if ( !metadata.region.isEmpty() && !metadata.site.isEmpty() )
      metadata.source = QStringLiteral( "metadata" );
    return metadata;
  }

  int findField( const QgsVectorLayer *layer, const QStringList &aliases )
  {
    const QgsFields fields = layer->fields();
    for ( const QString &alias : aliases )
    {
      const QString key = normalized( alias );
      for ( int i = 0; i < fields.count(); ++i )
        if ( normalized( fields.at( i ).name() ) == key )
          return i;
      for ( int i = 0; i < fields.count(); ++i )
        if ( normalized( layer->attributeAlias( i ) ) == key )
          return i;
    }
    return -1;
  }

  QString cleanTextValue( QString value )
  {
    value.replace( QLatin1Char( '\r' ), QLatin1Char( ' ' ) );
    value.replace( QLatin1Char( '\n' ), QLatin1Char( ' ' ) );
    value.replace( QLatin1Char( ',' ), QLatin1Char( ' ' ) );
    return value.trimmed();
  }

  QString preserveLandStarSource( const QByteArray &bytes, const QFileInfo &sourceInfo, QgsProject *project, QString *error )
  {
    if ( !project || project->homePath().trimmed().isEmpty() )
      return QString();

    QDir projectDirectory( project->homePath() );
    const QString relativeDirectory = QStringLiteral( "LandStar/원본" );
    if ( !projectDirectory.mkpath( relativeDirectory ) )
    {
      if ( error )
        *error = QObject::tr( "LandStar 원본 보관 폴더를 만들지 못했습니다." );
      return QString();
    }

    QString baseName = sourceInfo.completeBaseName().trimmed();
    baseName.replace( QRegularExpression( QStringLiteral( "[^0-9A-Za-z가-힣._-]+" ) ), QStringLiteral( "_" ) );
    baseName = baseName.left( 80 ).trimmed();
    if ( baseName.isEmpty() )
      baseName = QStringLiteral( "LandStar" );
    QString suffix = sourceInfo.suffix().toLower();
    if ( !QRegularExpression( QStringLiteral( "^[a-z0-9]{1,8}$" ) ).match( suffix ).hasMatch() )
      suffix = QStringLiteral( "txt" );
    const QString digest = QString::fromLatin1( QCryptographicHash::hash( bytes, QCryptographicHash::Sha256 ).toHex().left( 16 ) );
    const QString relativePath = QStringLiteral( "%1/%2_%3.%4" ).arg( relativeDirectory, baseName, digest, suffix );
    const QString absolutePath = projectDirectory.filePath( relativePath );
    if ( !QFileInfo::exists( absolutePath ) )
    {
      QSaveFile auditFile( absolutePath );
      if ( !auditFile.open( QIODevice::WriteOnly ) || auditFile.write( bytes ) != bytes.size() || !auditFile.commit() )
      {
        if ( error )
          *error = QObject::tr( "LandStar 원본 파일을 프로젝트 안에 안전하게 보관하지 못했습니다." );
        return QString();
      }
    }
    return QDir::fromNativeSeparators( relativePath );
  }

  QVariantMap errorResult( const QString &message )
  {
    return {
      { QStringLiteral( "ok" ), false },
      { QStringLiteral( "error" ), message },
      { QStringLiteral( "added" ), 0 },
      { QStringLiteral( "updated" ), 0 },
      { QStringLiteral( "skipped" ), 0 },
    };
  }
}

namespace
{
  const QStringList hiddenSurveyFields = { QStringLiteral( "gps_accuracy_m" ), QStringLiteral( "landstar_id" ),
    QStringLiteral( "landstar_code" ), QStringLiteral( "northing" ), QStringLiteral( "easting" ),
    QStringLiteral( "elevation" ), QStringLiteral( "fix_status" ) };

  bool hasBasicPhotoTab( QgsVectorLayer *layer, const QStringList &photos, bool legacyTime = false )
  {
    auto form = layer->editFormConfig();
    if ( form.layout() != Qgis::AttributeFormLayout::DragAndDrop ) return false;
    const auto tabs = form.invisibleRootContainer()->children();
    if ( tabs.size() != 2 || tabs[0]->type() != Qgis::AttributeEditorType::Container
         || tabs[1]->type() != Qgis::AttributeEditorType::Container || tabs[0]->name() != QStringLiteral( "기본 입력" )
         || tabs[1]->name() != QStringLiteral( "상세정보" ) ) return false;
    QStringList fields;
    for ( auto *item : static_cast<QgsAttributeEditorContainer *>( tabs[0] )->children() )
    {
      if ( item->type() != Qgis::AttributeEditorType::Field ) return false;
      fields << item->name();
    }
    QStringList expected = QStringList{QStringLiteral( "name" )} + photos + QStringList{QStringLiteral( "memo" )};
    if ( legacyTime ) expected << QStringLiteral( "surveyed_at" );
    return fields == expected;
  }

  bool isGeneratedFieldForm( QgsVectorLayer *layer, const QStringList &photos )
  {
    auto form = layer->editFormConfig();
    if ( !form.uiForm().isEmpty() || !form.initFunction().isEmpty() || !form.initCode().isEmpty() ) return false;
    if ( form.layout() == Qgis::AttributeFormLayout::AutoGenerated ) return true;
    if ( form.layout() != Qgis::AttributeFormLayout::DragAndDrop ) return false;
    QStringList fields;
    bool hasPhotoGroup = false;
    for ( auto *item : form.invisibleRootContainer()->children() )
    {
      if ( item->type() == Qgis::AttributeEditorType::Relation ) continue;
      if ( item->type() == Qgis::AttributeEditorType::Field ) { fields << item->name(); continue; }
      if ( item->type() != Qgis::AttributeEditorType::Container || hasPhotoGroup || item->name() != QStringLiteral( "현장사진" )
           || fields != QStringList{QStringLiteral( "name" )} ) return false;
      QStringList group;
      for ( auto *field : static_cast<QgsAttributeEditorContainer *>( item )->children() )
      {
        if ( field->type() != Qgis::AttributeEditorType::Field ) return false;
        group << field->name();
      }
      if ( group != photos ) return false;
      hasPhotoGroup = true;
    }
    if ( hasPhotoGroup )
    {
      QStringList oldFields;
      for ( const QString &field : QStringList{QStringLiteral( "name" ),QStringLiteral( "landstar_id" ),QStringLiteral( "landstar_code" ),
             QStringLiteral( "category" ),QStringLiteral( "memo" ),QStringLiteral( "color" ),QStringLiteral( "northing" ),
             QStringLiteral( "easting" ),QStringLiteral( "elevation" ),QStringLiteral( "fix_status" ),QStringLiteral( "gps_accuracy_m" ),
             QStringLiteral( "surveyed_at" ),QStringLiteral( "source_device" ),QStringLiteral( "created_at" )} )
        if ( layer->fields().indexFromName( field ) >= 0 ) oldFields << field;
      return fields == oldFields;
    }
    QStringList available = layer->fields().names();
    if ( !fields.contains( QStringLiteral( "fid" ) ) ) available.removeAll( QStringLiteral( "fid" ) );
    if ( !fields.contains( photos.last() ) ) available.removeAll( photos.last() );
    return fields == available;
  }

  bool isStockCompactForm( QgsVectorLayer *layer, const QStringList &photos )
  {
    // v1.2.9 generated a read-only timestamp on the basic tab. Migrate
    // just that exact template, retaining relations and user-defined layouts.
    const bool legacyTime = !hasBasicPhotoTab( layer, photos );
    if ( legacyTime && !layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/compactFieldFormV2" ) ).toBool() ) return false;
    if ( !hasBasicPhotoTab( layer, photos, legacyTime ) ) return false;
    auto form = layer->editFormConfig();
    if ( !form.uiForm().isEmpty() || !form.initFunction().isEmpty() || !form.initCode().isEmpty() ) return false;
    QStringList details;
    for ( auto *item : static_cast<QgsAttributeEditorContainer *>( form.invisibleRootContainer()->children()[1] )->children() )
    {
      if ( item->type() == Qgis::AttributeEditorType::Relation ) continue;
      if ( item->type() != Qgis::AttributeEditorType::Field ) return false;
      details << item->name();
    }
    QStringList expected;
    for ( const QString &field : layer->fields().names() )
      if ( !hiddenSurveyFields.contains( field ) && !photos.contains( field ) && field != QLatin1String( "name" )
           && field != QLatin1String( "memo" ) && field != QLatin1String( "fid" ) && field != QLatin1String( "object_id" ) )
        expected << field;
    if ( legacyTime ) expected.removeAll( QStringLiteral( "surveyed_at" ) );
    return details == expected;
  }
}

bool SungsanSurveyBridge::isDefaultFieldLayer( QgsProject *project, QgsVectorLayer *layer )
{
  if ( !project || !layer || !layer->isValid() || layer->geometryType() != Qgis::GeometryType::Point
       || layer->providerType() != QLatin1String( "ogr" ) ) return false;
  const QStringList defaultObjectNames = {
    QStringLiteral( "성산_현장객체" ), QStringLiteral( "성산 현장 객체" ),
    QStringLiteral( "성산 현장객체" ), QStringLiteral( "메타_현장객체" ),
    QStringLiteral( "메타이엔지_현장객체" ), QStringLiteral( "현장객체" ) };
  if ( !defaultObjectNames.contains( layer->name() ) ) return false;
  const QFileInfo database( layer->source().section( QLatin1Char( '|' ), 0, 0 ) );
  const QString db = database.fileName();
  const QString table = layer->source().section( QStringLiteral( "|layername=" ), 1, 1 ).section( QLatin1Char( '|' ), 0, 0 );
  // The shared plugin preserves the source table, appending _2, _3, ... on
  // collisions. Restrict that convention to its packaged data/field_data.gpkg.
  static const QRegularExpression collisionSuffix( QStringLiteral( "_(?:[2-9]|[1-9][0-9]+)$" ) );
  QString sharedTable = table;
  sharedTable.remove( collisionSuffix );
  const bool sharedObject = database.dir().dirName() == QLatin1String( "data" ) && db == QLatin1String( "field_data.gpkg" )
      && ( defaultObjectNames.contains( sharedTable ) || sharedTable == QLatin1String( "sungsan_field_objects" )
           || sharedTable == QLatin1String( "metaengi_field_objects" ) );
  if ( !( sharedObject
       || ( db == QLatin1String( "sungsan_field.gpkg" ) && table == QLatin1String( "sungsan_field_objects" ) )
       || ( db == QLatin1String( "metaengi_field.gpkg" ) && table == QLatin1String( "metaengi_field_objects" ) ) ) ) return false;
  for ( const QString &field : QStringList{QStringLiteral( "object_id" ),QStringLiteral( "name" ),QStringLiteral( "memo" ),
         QStringLiteral( "surveyed_at" ),QStringLiteral( "photo_near" ),QStringLiteral( "photo_far" ),QStringLiteral( "photo_other" )} )
    if ( layer->fields().indexFromName( field ) < 0 ) return false;
  for ( const auto &brand : {QStringLiteral( "SungsanMobileGIS" ),QStringLiteral( "MetaEngiMobileGIS" )} )
  {
    const QString ns = brand == QLatin1String( "SungsanMobileGIS" ) ? QStringLiteral( "kr.co.sungsan.mobilegis" ) : QStringLiteral( "kr.co.metaengi.mobilegis" );
    if ( project->readEntry( brand, QStringLiteral( "/fieldPackage" ) ) == ns + QStringLiteral( ".field-package/1" )
         && layer->customProperty( ns + QStringLiteral( "/fieldObjects" ) ).toBool()
         && layer->customProperty( ns + QStringLiteral( "/landstarImportTarget" ) ).toBool()
         && layer->customProperty( ns + QStringLiteral( "/fieldPackage" ) ).toBool()
         && layer->customProperty( ns + QStringLiteral( "/fieldPhotoLayerId" ), layer->id() ).toString() == layer->id() ) return true;
  }
  return false;
}

void SungsanSurveyBridge::setDefaultFieldForm( QgsVectorLayer *layer, const QStringList &photoFields )
{
  QgsEditFormConfig formConfig = layer->editFormConfig();
  QList<QgsAttributeEditorElement *> savedRelations;
  for ( QgsAttributeEditorElement *element : formConfig.invisibleRootContainer()->findElements( Qgis::AttributeEditorType::Relation ) )
    savedRelations.append( element->clone( nullptr ) );
  formConfig.clearTabs();
  formConfig.setLayout( Qgis::AttributeFormLayout::DragAndDrop );
  QgsAttributeEditorContainer *root = formConfig.invisibleRootContainer();
  auto *basic = new QgsAttributeEditorContainer( tr( "기본 입력" ), root );
  auto *details = new QgsAttributeEditorContainer( tr( "상세정보" ), root );
  QStringList basicFields{ QStringLiteral( "name" ) };
  basicFields.append( photoFields );
  basicFields.append( QStringLiteral( "memo" ) );
  for ( const QString &name : std::as_const( basicFields ) )
  {
    const int index = layer->fields().lookupField( name );
    if ( index >= 0 )
      basic->addChildElement( new QgsAttributeEditorField( name, index, basic ) );
  }
  for ( int index = 0; index < layer->fields().size(); ++index )
  {
    const QString name = layer->fields().at( index ).name();
    if ( !basicFields.contains( name ) && !hiddenSurveyFields.contains( name ) && name != QLatin1String( "fid" ) && name != QLatin1String( "object_id" ) )
      details->addChildElement( new QgsAttributeEditorField( name, index, details ) );
  }
  root->addChildElement( basic );
  for ( QgsAttributeEditorElement *element : std::as_const( savedRelations ) )
  {
    details->addChildElement( element->clone( details ) );
    delete element;
  }
  root->addChildElement( details );
  layer->setEditFormConfig( formConfig );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/compactFieldFormV2" ), true );
}

SungsanSurveyBridge::SungsanSurveyBridge( QObject *parent )
  : QObject( parent )
{}

QVariantMap SungsanSurveyBridge::prepareFieldSurveyLayer( QgsProject *project, QgsVectorLayer *layer )
{
  const bool standardObjectLayer = isDefaultFieldLayer( project, layer );
  const auto result = [standardObjectLayer]( const bool ok, const bool prepared, const QString &warning = QString(), const QString &error = QString() ) {
    return QVariantMap{
      { QStringLiteral( "ok" ), ok },
      { QStringLiteral( "prepared" ), prepared },
      { QStringLiteral( "requiresManagedPhotos" ), standardObjectLayer },
      { QStringLiteral( "warning" ), warning },
      { QStringLiteral( "error" ), error },
      { QStringLiteral( "fieldsAdded" ), QStringList() },
      { QStringLiteral( "photoFields" ), QStringList() },
      { QStringLiteral( "objectNameField" ), QString() },
      { QStringLiteral( "photoFolder" ), QString() },
    };
  };

  if ( !layer || !layer->isValid() )
    return result( false, false, QString(), tr( "사진 기능을 준비할 유효한 조사 레이어가 없습니다." ) );

  if ( standardObjectLayer )
  {
    // Adopt desktop metadata without moving files or changing stored attributes.
    const QStringList properties = { QStringLiteral( "fieldPhotoFields" ), QStringLiteral( "photoObjectNameField" ),
      QStringLiteral( "fieldPhotoFolder" ), QStringLiteral( "fieldObjects" ), QStringLiteral( "landstarImportTarget" ) };
    for ( const QString &key : properties )
    {
      const QString target = QStringLiteral( "kr.co.metaengi.mobilegis/" ) + key;
      const QVariant legacy = layer->customProperty( QStringLiteral( "kr.co.sungsan.mobilegis/" ) + key );
      if ( !layer->customProperty( target ).isValid() && legacy.isValid() )
        layer->setCustomProperty( target, legacy );
    }
    layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldObjects" ), true );
    if ( !layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/photoObjectNameField" ) ).isValid() )
      layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/photoObjectNameField" ), QStringLiteral( "name" ) );
  }

  const Qgis::GeometryType geometryType = QgsWkbTypes::geometryType( layer->wkbType() );
  if ( geometryType != Qgis::GeometryType::Point
       && geometryType != Qgis::GeometryType::Line
       && geometryType != Qgis::GeometryType::Polygon )
  {
    return result( true, false, tr( "선택한 레이어는 포인트·라인·폴리곤 레이어가 아니어서 사진 기능만 준비하지 않았습니다." ) );
  }

  if ( layer->readOnly() || !layer->supportsEditing() )
    return result( true, false, tr( "선택한 레이어는 읽기 전용이어서 사진 필드를 준비하지 않았습니다. 조회는 계속할 수 있습니다." ) );

  const auto isStringField = [layer]( const QString &fieldName ) {
    const int fieldIndex = layer->fields().lookupField( fieldName );
    return fieldIndex >= 0 && layer->fields().at( fieldIndex ).type() == QMetaType::QString;
  };

  // Prefer a previously prepared four-field mapping, then reuse the legacy
  // Sungsan fields slot by slot. Short ss_photoN names remain valid for DBF
  // providers with a ten-character field-name limit.
  QStringList photoFields;
  const QByteArray configuredPhotoFieldsJson = layer->customProperty(
    QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFields" ) ).toString().toUtf8();
  const QJsonDocument configuredPhotoFieldsDocument = QJsonDocument::fromJson( configuredPhotoFieldsJson );
  if ( configuredPhotoFieldsDocument.isArray() && configuredPhotoFieldsDocument.array().size() == 4 )
  {
    QStringList configuredFields;
    for ( const QJsonValue &value : configuredPhotoFieldsDocument.array() )
      configuredFields.append( value.toString() );
    if ( std::all_of( configuredFields.cbegin(), configuredFields.cend(), isStringField ) )
      photoFields = configuredFields;
  }

  const QStringList legacyPhotoFields = {
    QStringLiteral( "photo_near" ),
    QStringLiteral( "photo_far" ),
    QStringLiteral( "photo_other" ),
    QStringLiteral( "photo_other_2" ),
  };
  const QStringList managedPhotoFields = {
    QStringLiteral( "ss_photo1" ),
    QStringLiteral( "ss_photo2" ),
    QStringLiteral( "ss_photo3" ),
    QStringLiteral( "ss_photo4" ),
  };

  if ( photoFields.isEmpty() )
  {
    for ( int slot = 0; slot < managedPhotoFields.size(); ++slot )
    {
      if ( isStringField( legacyPhotoFields.at( slot ) ) )
        photoFields.append( legacyPhotoFields.at( slot ) );
      else
        photoFields.append( managedPhotoFields.at( slot ) );
    }
  }

  QStringList missingFields;
  for ( const QString &fieldName : std::as_const( photoFields ) )
  {
    if ( !isStringField( fieldName ) )
      missingFields.append( fieldName );
  }

  QStringList fieldsAdded;
  if ( !missingFields.isEmpty() )
  {
    // Never commit or roll back a session owned by the operator. QField can
    // call this method again after that edit has been saved.
    if ( layer->isEditable() )
    {
      QVariantMap warningResult = result( true, false, tr( "레이어에 저장되지 않은 편집이 있어 사진 필드를 추가하지 않았습니다. 현재 편집을 저장한 뒤 다시 시도해 주세요. 조사는 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }

    QgsVectorDataProvider *provider = layer->dataProvider();
    const QString providerType = layer->providerType().toLower();
    const bool localSchemaProvider = providerType == QLatin1String( "ogr" )
                                     || providerType == QLatin1String( "spatialite" );
    if ( !localSchemaProvider )
    {
      QVariantMap warningResult = result( true, false, tr( "공유·원격 데이터베이스의 스키마는 앱이 자동으로 바꾸지 않습니다. QGIS에서 사진 필드 4개를 준비하면 속성 조사는 그대로 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }
    if ( !provider || !( provider->capabilities() & Qgis::VectorProviderCapability::AddAttributes ) )
    {
      QVariantMap warningResult = result( true, false, tr( "이 데이터 형식은 앱에서 사진 필드를 추가할 수 없습니다. QGIS에서 사진 필드를 준비하면 속성 조사는 그대로 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }

    if ( !layer->startEditing() )
    {
      QVariantMap warningResult = result( true, false, tr( "사진 필드 추가를 위한 편집을 시작하지 못했습니다. 기존 데이터는 변경하지 않았으며 조사는 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }

    bool fieldsStaged = true;
    for ( const QString &fieldName : std::as_const( missingFields ) )
    {
      // 254 characters remains portable to DBF-backed shapefiles while being
      // ample for a project-relative attachment path.
      if ( !layer->addAttribute( QgsField( fieldName, QMetaType::QString, QString(), 254 ) ) )
      {
        fieldsStaged = false;
        break;
      }
      fieldsAdded.append( fieldName );
    }

    if ( !fieldsStaged )
    {
      layer->rollBack();
      layer->updateFields();
      QVariantMap warningResult = result( true, false, tr( "사진 필드를 모두 추가하지 못해 이번 변경을 취소했습니다. 기존 데이터는 유지되며 조사는 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }

    if ( !layer->commitChanges() )
    {
      const QString details = layer->commitErrors().join( QStringLiteral( "; " ) );
      layer->rollBack();
      layer->updateFields();
      QVariantMap warningResult = result(
        true, false,
        details.isEmpty()
          ? tr( "사진 필드를 저장하지 못해 변경을 취소했습니다. 기존 데이터는 유지되며 조사는 계속할 수 있습니다." )
          : tr( "사진 필드를 저장하지 못해 변경을 취소했습니다: %1" ).arg( details ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      return warningResult;
    }
    layer->updateFields();
  }

  for ( const QString &fieldName : std::as_const( photoFields ) )
  {
    if ( !isStringField( fieldName ) )
    {
      QVariantMap warningResult = result( true, false, tr( "사진 필드 구성을 확인하지 못했습니다. 기존 데이터는 유지되며 조사는 계속할 수 있습니다." ) );
      warningResult[QStringLiteral( "photoFields" )] = photoFields;
      warningResult[QStringLiteral( "fieldsAdded" )] = fieldsAdded;
      return warningResult;
    }
  }

  const bool standardForm = standardObjectLayer && ( isGeneratedFieldForm( layer, photoFields ) || isStockCompactForm( layer, photoFields ) );
  if ( standardForm )
    layer->setName( QStringLiteral( "현장객체" ) );

  // A desktop-prepared choice wins. Otherwise prefer common Korean GIS asset
  // identifiers before generic name/id fields.
  QString objectNameField = layer->customProperty(
    QStringLiteral( "kr.co.metaengi.mobilegis/photoObjectNameField" ) ).toString().trimmed();
  if ( objectNameField.isEmpty() || layer->fields().lookupField( objectNameField ) < 0 )
  {
    objectNameField.clear();
    const QStringList objectNameAliases = {
      QStringLiteral( "관리번호" ), QStringLiteral( "시설물관리번호" ), QStringLiteral( "시설물번호" ),
      QStringLiteral( "mng_num" ), QStringLiteral( "mng_no" ), QStringLiteral( "manage_no" ),
      QStringLiteral( "management_no" ), QStringLiteral( "asset_no" ), QStringLiteral( "asset_id" ),
      QStringLiteral( "facility_no" ), QStringLiteral( "facility_id" ), QStringLiteral( "객체명" ),
      QStringLiteral( "측점명" ), QStringLiteral( "point_name" ), QStringLiteral( "object_name" ),
      QStringLiteral( "obj_name" ), QStringLiteral( "landstar_id" ), QStringLiteral( "name" ),
      QStringLiteral( "no" ), QStringLiteral( "code" ), QStringLiteral( "object_id" ),
      QStringLiteral( "uuid" ), QStringLiteral( "id" ), QStringLiteral( "fid" ),
    };

    for ( const QString &alias : objectNameAliases )
    {
      for ( int fieldIndex = 0; fieldIndex < layer->fields().size(); ++fieldIndex )
      {
        const QString fieldName = layer->fields().at( fieldIndex ).name();
        if ( normalized( fieldName ) == normalized( alias )
             || normalized( layer->attributeDisplayName( fieldIndex ) ) == normalized( alias ) )
        {
          objectNameField = fieldName;
          break;
        }
      }
      if ( !objectNameField.isEmpty() )
        break;
    }
  }

  QStringList warnings;
  const auto safeLayerFolderComponent = []( QString name, const QString &layerId ) {
    name = name.trimmed();
    name.replace( QRegularExpression( QStringLiteral( "[\\x00-\\x1f/\\\\:*?\"<>|]+" ) ), QStringLiteral( "_" ) );
    name.replace( QRegularExpression( QStringLiteral( "[. ]+$" ) ), QString() );
    if ( name.isEmpty() || name == QLatin1String( "." ) || name == QLatin1String( ".." ) )
      name = QStringLiteral( "layer_%1" ).arg( layerId.left( 12 ) );
    if ( name.size() > 80 )
    {
      name = name.left( 80 ).trimmed();
      name.replace( QRegularExpression( QStringLiteral( "[. ]+$" ) ), QString() );
    }
    if ( name.isEmpty() )
      name = QStringLiteral( "layer_%1" ).arg( layerId.left( 12 ) );
    return name;
  };

  const QString safeLayerName = safeLayerFolderComponent( layer->name(), layer->id() );
  const QString photoFolderProperty = QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFolder" );
  const QString configuredPhotoFolder = layer->customProperty( photoFolderProperty ).toString().trimmed();
  QString photoFolder = configuredPhotoFolder;
  if ( photoFolder.isEmpty() )
  {
    bool layerFolderCollision = false;
    const QString defaultPhotoFolder = QStringLiteral( "images/%1" ).arg( safeLayerName );
    if ( project )
    {
      const QMap<QString, QgsMapLayer *> projectLayers = project->mapLayers();
      for ( QgsMapLayer *candidate : projectLayers )
      {
        QgsVectorLayer *candidateLayer = qobject_cast<QgsVectorLayer *>( candidate );
        if ( !candidateLayer || candidateLayer == layer || candidateLayer->id() == layer->id() )
          continue;

        const QString candidateFolder = candidateLayer->customProperty( photoFolderProperty ).toString().trimmed();
        const QString candidateSafeName = safeLayerFolderComponent( candidateLayer->name(), candidateLayer->id() );
        if ( candidateLayer->name().compare( layer->name(), Qt::CaseInsensitive ) == 0
             || candidateSafeName.compare( safeLayerName, Qt::CaseInsensitive ) == 0
             || ( !candidateFolder.isEmpty() && candidateFolder.compare( defaultPhotoFolder, Qt::CaseInsensitive ) == 0 ) )
        {
          layerFolderCollision = true;
          break;
        }
      }
    }

    if ( layerFolderCollision )
    {
      const QString layerIdSuffix = QString::fromLatin1(
        QCryptographicHash::hash( layer->id().toUtf8(), QCryptographicHash::Sha256 ).toHex().left( 8 ) );
      photoFolder = QStringLiteral( "%1_%2" ).arg( defaultPhotoFolder, layerIdSuffix );
    }
    else
    {
      photoFolder = defaultPhotoFolder;
    }
  }

  if ( !project || project->homePath().trimmed().isEmpty() )
  {
    warnings.append( tr( "프로젝트 저장 위치가 없어 사진 폴더를 미리 만들지 못했습니다. 프로젝트를 저장한 뒤 사진을 촬영해 주세요." ) );
  }
  else if ( !QDir( project->homePath() ).mkpath( photoFolder ) )
  {
    warnings.append( tr( "사진 폴더(%1)를 만들지 못했습니다. 저장 공간 권한과 여유 공간을 확인해 주세요." ).arg( photoFolder ) );
  }

  if ( project )
  {
    QStringList attachmentDirectories = project->readListEntry(
      QStringLiteral( "qfieldsync" ), QStringLiteral( "attachmentDirs" ), QStringList() );
    if ( !attachmentDirectories.contains( QStringLiteral( "images" ) ) )
    {
      attachmentDirectories.append( QStringLiteral( "images" ) );
      project->writeEntry( QStringLiteral( "qfieldsync" ), QStringLiteral( "attachmentDirs" ), attachmentDirectories );
    }
  }

  QVariantMap photoWidgetOptions;
  photoWidgetOptions.insert( QStringLiteral( "DocumentViewer" ), 1 );
  photoWidgetOptions.insert( QStringLiteral( "FileWidget" ), true );
  photoWidgetOptions.insert( QStringLiteral( "FileWidgetButton" ), true );
  photoWidgetOptions.insert( QStringLiteral( "RelativeStorage" ), 1 );
  photoWidgetOptions.insert( QStringLiteral( "StorageMode" ), 0 );
  photoWidgetOptions.insert( QStringLiteral( "UseLink" ), false );

  const QStringList photoAliases = {
    tr( "근경" ), tr( "원경" ), tr( "기타" ), tr( "기타2" ),
  };

  QJsonObject attachmentNaming;
  const QByteArray currentNamingJson = layer->customProperty( QStringLiteral( "QFieldSync/attachment_naming" ) ).toString().toUtf8();
  const QJsonDocument currentNamingDocument = QJsonDocument::fromJson( currentNamingJson );
  if ( currentNamingDocument.isObject() )
    attachmentNaming = currentNamingDocument.object();

  const QString escapedPhotoFolder = QString( photoFolder ).replace( QLatin1Char( '\'' ), QStringLiteral( "''" ) );
  QString objectNameExpression;
  QString objectNameSafeExpression;
  QString duplicateNameSuffixExpression = QStringLiteral( "''" );
  if ( !objectNameField.isEmpty() )
  {
    objectNameExpression = QStringLiteral( "nullif(trim(to_string(%1)), '')" )
                             .arg( QgsExpression::quotedColumnRef( objectNameField ) );
    objectNameSafeExpression = QStringLiteral(
      "regexp_replace(replace(coalesce(%1, '객체_' || to_string($id)), char(92), '_'), "
      "'[/:*?\"<>|]', '_')" )
                                 .arg( objectNameExpression );
    duplicateNameSuffixExpression = QStringLiteral(
      "if(%1 IS NOT NULL AND aggregate(@layer, 'count', $id, "
      "filter := $id != @current_fid AND lower(%2) = lower(@object_name_safe)) > 0, "
      "'_' || to_string(@current_fid), '')" )
                                      .arg( objectNameExpression, objectNameSafeExpression );
  }
  else
  {
    objectNameExpression = QStringLiteral( "NULL" );
    objectNameSafeExpression = QStringLiteral(
      "regexp_replace(replace('객체_' || to_string($id), char(92), '_'), '[/:*?\"<>|]', '_')" );
    warnings.append( tr( "객체명 필드를 자동으로 찾지 못해 내부 객체 ID를 사진 파일명에 사용합니다. 레이어 설정에서 객체명 필드를 지정할 수 있습니다." ) );
  }

  const QString photoNameBaseExpression = QStringLiteral(
    "with_variable('current_fid', $id, "
    "with_variable('object_name_safe', %1, "
    "'%2/' || @object_name_safe || %3 || '%4'))" );
  const QStringList fixedPhotoSuffixes = {
    QStringLiteral( " (1).{extension}" ),
    QStringLiteral( " (2).{extension}" ),
    QStringLiteral( " (3).{extension}" ),
    QStringLiteral( " (4).{extension}" ),
  };

  QJsonArray photoFieldsJson;
  for ( int slot = 0; slot < photoFields.size(); ++slot )
  {
    const QString fieldName = photoFields.at( slot );
    const int fieldIndex = layer->fields().lookupField( fieldName );
    layer->setFieldAlias( fieldIndex, photoAliases.at( slot ) );
    QVariantMap options = layer->editorWidgetSetup( fieldIndex ).config();
    const bool existingRoot = layer->editorWidgetSetup( fieldIndex ).type() == QStringLiteral( "ExternalResource" )
                              && options.value( QStringLiteral( "RelativeStorage" ) ).toInt() == 2;
    for ( auto it = photoWidgetOptions.constBegin(); it != photoWidgetOptions.constEnd(); ++it )
    {
      if ( !existingRoot || it.key() != QStringLiteral( "RelativeStorage" ) )
        options.insert( it.key(), it.value() );
    }
    if ( existingRoot )
      configureManagedPhotoRoot( options, fieldName );
    layer->setEditorWidgetSetup( fieldIndex, QgsEditorWidgetSetup( QStringLiteral( "ExternalResource" ), options ) );
    attachmentNaming.insert(
      fieldName,
      photoNameBaseExpression.arg( objectNameSafeExpression, escapedPhotoFolder, duplicateNameSuffixExpression, fixedPhotoSuffixes.at( slot ) ) );
    photoFieldsJson.append( fieldName );
  }

  // Custom drag-and-drop forms only display elements which are explicitly in
  // their tree. Preserve the operator's complete form and append just the
  // missing photo fields to one "현장사진" container. Auto-generated and UI
  // file forms need no tree changes and will discover the new fields normally.
  QgsEditFormConfig formConfig = layer->editFormConfig();
  if ( standardForm )
  {
    for ( const QString &name : hiddenSurveyFields )
    {
      const int index = layer->fields().lookupField( name );
      if ( index >= 0 )
        layer->setEditorWidgetSetup( index, QgsEditorWidgetSetup( QStringLiteral( "Hidden" ), QVariantMap() ) );
    }
    const int timeIndex = layer->fields().lookupField( QStringLiteral( "surveyed_at" ) );
    if ( timeIndex >= 0 )
      layer->setDefaultValueDefinition( timeIndex, QgsDefaultValue( QStringLiteral( "now()" ), false ) );
  }
  if ( standardForm && !hasBasicPhotoTab( layer, photoFields ) )
  {
    setDefaultFieldForm( layer, photoFields );
    formConfig = layer->editFormConfig();
  }
  if ( formConfig.layout() == Qgis::AttributeFormLayout::DragAndDrop )
  {
    QgsAttributeEditorContainer *formRoot = formConfig.invisibleRootContainer();
    if ( formRoot )
    {
      QSet<QString> fieldsInForm;
      const QList<QgsAttributeEditorElement *> fieldElements = formRoot->findElements( Qgis::AttributeEditorType::Field );
      for ( const QgsAttributeEditorElement *element : fieldElements )
        fieldsInForm.insert( element->name() );

      QgsAttributeEditorContainer *photoContainer = nullptr;
      const QList<QgsAttributeEditorElement *> containerElements = formRoot->findElements( Qgis::AttributeEditorType::Container );
      for ( QgsAttributeEditorElement *element : containerElements )
      {
        if ( element->name() == QStringLiteral( "현장사진" ) )
        {
          photoContainer = static_cast<QgsAttributeEditorContainer *>( element );
          break;
        }
      }

      bool formChanged = false;
      for ( const QString &fieldName : std::as_const( photoFields ) )
      {
        if ( fieldsInForm.contains( fieldName ) || ( !standardForm && !fieldsAdded.contains( fieldName ) ) )
          continue;

        if ( !photoContainer )
        {
          photoContainer = new QgsAttributeEditorContainer( tr( "현장사진" ), formRoot );
          formRoot->addChildElement( photoContainer );
          formChanged = true;
        }

        const int fieldIndex = layer->fields().lookupField( fieldName );
        photoContainer->addChildElement( new QgsAttributeEditorField( fieldName, fieldIndex, photoContainer ) );
        fieldsInForm.insert( fieldName );
        formChanged = true;
      }

      if ( formChanged )
        layer->setEditFormConfig( formConfig );
    }
    else
    {
      warnings.append( tr( "레이어의 사용자 정의 입력 폼을 읽지 못해 사진 필드를 폼에 배치하지 못했습니다. QGIS 레이어 속성에서 폼 구성을 확인해 주세요." ) );
    }
  }

  layer->setCustomProperty( QStringLiteral( "QFieldSync/attachment_naming" ),
                            QString::fromUtf8( QJsonDocument( attachmentNaming ).toJson( QJsonDocument::Compact ) ) );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/saveFieldPhotosToGallery" ), true );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/managedFieldPhotos" ), true );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFields" ),
                            QString::fromUtf8( QJsonDocument( photoFieldsJson ).toJson( QJsonDocument::Compact ) ) );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/photoObjectNameField" ), objectNameField );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFolder" ), photoFolder );

  // Keep non-sensitive identifiers with the portable layer configuration so
  // an exported photo can be traced back to its project, layer and feature
  // identity rule without exposing an operator name, device ID or file path.
  QString trackingProjectId;
  if ( project )
  {
    trackingProjectId = project->readEntry(
      QStringLiteral( "MetaEngiMobileGIS" ), QStringLiteral( "/fieldPhotoProjectId" ), QString() ).trimmed();
    if ( trackingProjectId.isEmpty() )
    {
      trackingProjectId = QUuid::createUuid().toString( QUuid::WithoutBraces );
      project->writeEntry(
        QStringLiteral( "MetaEngiMobileGIS" ), QStringLiteral( "/fieldPhotoProjectId" ), trackingProjectId );
    }
  }

  QString featureIdField;
  const QStringList stableFeatureIdCandidates = {
    QStringLiteral( "object_id" ), QStringLiteral( "uuid" ),
    QStringLiteral( "globalid" ), QStringLiteral( "guid" ),
  };
  for ( const QString &candidate : stableFeatureIdCandidates )
  {
    const int fieldIndex = layer->fields().lookupField( candidate );
    if ( fieldIndex >= 0 )
    {
      featureIdField = layer->fields().at( fieldIndex ).name();
      break;
    }
  }
  if ( featureIdField.isEmpty() && layer->dataProvider() )
  {
    const auto primaryKeyIndexes = layer->dataProvider()->pkAttributeIndexes();
    if ( primaryKeyIndexes.size() == 1 && primaryKeyIndexes.constFirst() >= 0
         && primaryKeyIndexes.constFirst() < layer->fields().size() )
    {
      featureIdField = layer->fields().at( primaryKeyIndexes.constFirst() ).name();
    }
  }

  QString featureIdExpression = QStringLiteral( "to_string($id)" );
  if ( !featureIdField.isEmpty() )
  {
    featureIdExpression = QStringLiteral( "coalesce(nullif(trim(to_string(%1)), ''), to_string($id))" )
                            .arg( QgsExpression::quotedColumnRef( featureIdField ) );
  }

  if ( !trackingProjectId.isEmpty() )
    layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoProjectId" ), trackingProjectId );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoLayerId" ), layer->id() );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFeatureIdField" ), featureIdField );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFeatureIdExpression" ), featureIdExpression );
  layer->setCustomProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoMetadataVersion" ), 1 );
  if ( project )
    project->setDirty( true );

  QVariantMap successResult = result( true, true, warnings.join( QLatin1Char( '\n' ) ) );
  successResult[QStringLiteral( "fieldsAdded" )] = fieldsAdded;
  successResult[QStringLiteral( "photoFields" )] = photoFields;
  successResult[QStringLiteral( "objectNameField" )] = objectNameField;
  successResult[QStringLiteral( "photoFolder" )] = photoFolder;
  successResult[QStringLiteral( "trackingProjectId" )] = trackingProjectId;
  successResult[QStringLiteral( "trackingLayerId" )] = layer->id();
  successResult[QStringLiteral( "trackingFeatureIdExpression" )] = featureIdExpression;
  successResult[QStringLiteral( "layerName" )] = layer->name();
  successResult[QStringLiteral( "layerId" )] = layer->id();
  return successResult;
}

QVariantMap SungsanSurveyBridge::prepareFieldSurveyProject( QgsProject *project )
{
  QVariantMap projectResult{
    { QStringLiteral( "ok" ), project != nullptr },
    { QStringLiteral( "prepared" ), 0 },
    { QStringLiteral( "skipped" ), 0 },
    { QStringLiteral( "failed" ), 0 },
    { QStringLiteral( "warnings" ), QStringList() },
    { QStringLiteral( "error" ), QString() },
  };

  if ( !project )
  {
    projectResult[QStringLiteral( "error" )] = tr( "사진 기능을 준비할 프로젝트가 없습니다." );
    return projectResult;
  }

  int prepared = 0;
  int skipped = 0;
  int failed = 0;
  QStringList warnings;
  const QMap<QString, QgsMapLayer *> projectLayers = project->mapLayers();
  for ( QgsMapLayer *mapLayer : projectLayers )
  {
    QgsVectorLayer *vectorLayer = qobject_cast<QgsVectorLayer *>( mapLayer );
    if ( !vectorLayer )
      continue;

    const Qgis::GeometryType geometryType = QgsWkbTypes::geometryType( vectorLayer->wkbType() );
    if ( geometryType != Qgis::GeometryType::Point
         && geometryType != Qgis::GeometryType::Line
         && geometryType != Qgis::GeometryType::Polygon )
      continue;

    const QVariantMap layerResult = prepareFieldSurveyLayer( project, vectorLayer );
    if ( !layerResult.value( QStringLiteral( "ok" ) ).toBool() )
    {
      ++failed;
      const QString error = layerResult.value( QStringLiteral( "error" ) ).toString().trimmed();
      if ( !error.isEmpty() )
        warnings.append( tr( "%1: %2" ).arg( vectorLayer->name(), error ) );
    }
    else if ( layerResult.value( QStringLiteral( "prepared" ) ).toBool() )
    {
      ++prepared;
      const QString warning = layerResult.value( QStringLiteral( "warning" ) ).toString().trimmed();
      if ( !warning.isEmpty() )
        warnings.append( tr( "%1: %2" ).arg( vectorLayer->name(), warning ) );
    }
    else
    {
      ++skipped;
      const QString warning = layerResult.value( QStringLiteral( "warning" ) ).toString().trimmed();
      if ( !warning.isEmpty() )
        warnings.append( tr( "%1: %2" ).arg( vectorLayer->name(), warning ) );
    }
  }

  projectResult[QStringLiteral( "prepared" )] = prepared;
  projectResult[QStringLiteral( "skipped" )] = skipped;
  projectResult[QStringLiteral( "failed" )] = failed;
  projectResult[QStringLiteral( "warnings" )] = warnings;
  projectResult[QStringLiteral( "ok" )] = failed == 0;
  return projectResult;
}

QVariantMap SungsanSurveyBridge::queryLandStarMetadata( const QString &filePath ) const
{
  const QFileInfo info( filePath );
  if ( !info.isFile() || info.size() <= 0 )
    return errorResult( tr( "LandStar 측점 파일을 찾지 못했습니다." ) );
  if ( info.size() > MAX_POINT_FILE_BYTES )
    return errorResult( tr( "LandStar 측점 파일이 안전 제한(25 MB)을 초과했습니다." ) );

  QFile file( filePath );
  if ( !file.open( QIODevice::ReadOnly ) )
    return errorResult( tr( "LandStar 측점 파일을 읽지 못했습니다." ) );

  const QByteArray bytes = file.readAll();
  file.close();
  if ( bytes.size() > MAX_POINT_FILE_BYTES )
    return errorResult( tr( "LandStar 측점 파일이 안전 제한(25 MB)을 초과했습니다." ) );
  const QByteArray normalized = bytes.startsWith( QByteArrayLiteral( "\xEF\xBB\xBF" ) ) ? bytes.mid( 3 ) : bytes;

  QStringDecoder decoder( QStringConverter::Utf8 );
  QString text = decoder.decode( normalized );
  if ( decoder.hasError() )
  {
    const QTextCodec *fallbackCodec = QTextCodec::codecForName( "CP949" );
    if ( fallbackCodec )
    {
      text = fallbackCodec->toUnicode( normalized );
    }
    else
    {
      text = QString::fromLocal8Bit( normalized );
    }
  }

  const LandStarMetadata metadata = detectLandStarMetadata( text, filePath );
  return QVariantMap{
    { QStringLiteral( "ok" ), true },
    { QStringLiteral( "error" ), QString() },
    { QStringLiteral( "project_region" ), metadata.region },
    { QStringLiteral( "project_site" ), metadata.site },
    { QStringLiteral( "project_name" ), metadata.projectName },
    { QStringLiteral( "work_date" ), metadata.workDate },
    { QStringLiteral( "source" ), metadata.source },
  };
}

QgsVectorLayer *SungsanSurveyBridge::selectTargetLayer( QgsProject *project, QgsVectorLayer *preferredLayer, QString *error ) const
{
  if ( error )
    error->clear();

  const auto usableFieldObjectLayer = []( QgsVectorLayer *layer ) {
    if ( !layer || !layer->isValid() || QgsWkbTypes::geometryType( layer->wkbType() ) != Qgis::GeometryType::Point
         || !QgsWkbTypes::hasZ( layer->wkbType() ) || layer->readOnly() || !layer->supportsEditing() )
      return false;

    const bool markedForFieldObjects = layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldObjects" ), false ).toBool()
                                       || layer->customProperty( QStringLiteral( "kr.co.sungsan.mobilegis/fieldObjects" ), false ).toBool()
                                       || layer->name() == QStringLiteral( "성산_현장객체" )
                                       || layer->name() == QStringLiteral( "메타이엔지_현장객체" );
    if ( !markedForFieldObjects )
      return false;

    // Current Meta projects store coordinates in the geometry. Legacy projects
    // can additionally store the original instrument attributes.
    const QStringList requiredFields = {
      QStringLiteral( "object_id" ), QStringLiteral( "name" ), QStringLiteral( "surveyed_at" ),
      QStringLiteral( "source_device" ), QStringLiteral( "photo_near" ),
      QStringLiteral( "photo_far" ), QStringLiteral( "photo_other" ),
    };
    return std::all_of( requiredFields.cbegin(), requiredFields.cend(), [layer]( const QString &fieldName ) {
      return findField( layer, { fieldName } ) >= 0;
    } );
  };

  if ( !project )
    return nullptr;

  QList<QgsVectorLayer *> explicitTargets;
  QList<QgsVectorLayer *> compatibleTargets;
  const auto layers = project->mapLayers();
  for ( QgsMapLayer *mapLayer : layers )
  {
    QgsVectorLayer *layer = qobject_cast<QgsVectorLayer *>( mapLayer );
    if ( !usableFieldObjectLayer( layer ) )
      continue;

    compatibleTargets.append( layer );
    if ( layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/landstarImportTarget" ), false ).toBool()
         || layer->customProperty( QStringLiteral( "kr.co.sungsan.mobilegis/landstarImportTarget" ), false ).toBool() )
      explicitTargets.append( layer );
  }

  if ( explicitTargets.isEmpty() && compatibleTargets.contains( preferredLayer ) )
    return preferredLayer;
  const QList<QgsVectorLayer *> &candidates = explicitTargets.isEmpty() ? compatibleTargets : explicitTargets;
  if ( candidates.size() == 1 )
    return candidates.constFirst();
  if ( candidates.size() > 1 && error )
  {
    QStringList layerNames;
    layerNames.reserve( candidates.size() );
    for ( const QgsVectorLayer *candidate : candidates )
      layerNames.append( candidate->name() );
    *error = tr( "LandStar 저장 대상 레이어가 여러 개입니다(%1). PC 플러그인에서 대상 레이어를 하나만 지정해 현장 패키지를 다시 만들어 주세요." ).arg( layerNames.join( QStringLiteral( ", " ) ) );
  }
  return nullptr;
}

QVariantMap SungsanSurveyBridge::importLandStarFile( const QString &filePath, QgsProject *project, QgsVectorLayer *preferredLayer, bool allowNew, bool allowUpdate )
{
  const QFileInfo info( filePath );
  if ( !info.isFile() || info.size() <= 0 )
    return errorResult( tr( "LandStar 측점 파일을 찾지 못했습니다." ) );
  if ( info.size() > MAX_POINT_FILE_BYTES )
    return errorResult( tr( "LandStar 측점 파일이 안전 제한(25 MB)을 초과했습니다." ) );

  QString targetLayerError;
  QgsVectorLayer *layer = selectTargetLayer( project, preferredLayer, &targetLayerError );
  if ( !layer )
    return errorResult( targetLayerError.isEmpty()
                          ? tr( "측점을 저장할 현장객체 레이어가 없습니다. PC 플러그인에서 현장 패키지를 다시 만들어 주세요." )
                          : targetLayerError );

  QFile file( filePath );
  if ( !file.open( QIODevice::ReadOnly ) )
    return errorResult( tr( "LandStar 측점 파일을 읽지 못했습니다." ) );
  QByteArray bytes = file.readAll();
  file.close();
  QByteArray auditBytes = bytes;
  QFile rawAuditFile( filePath + QStringLiteral( ".source" ) );
  if ( rawAuditFile.exists() && rawAuditFile.size() > 0 && rawAuditFile.size() <= MAX_POINT_FILE_BYTES
       && rawAuditFile.open( QIODevice::ReadOnly ) )
  {
    const QByteArray rawBytes = rawAuditFile.readAll();
    rawAuditFile.close();
    if ( !rawBytes.isEmpty() && rawBytes.size() <= MAX_POINT_FILE_BYTES )
      auditBytes = rawBytes;
  }
  if ( bytes.startsWith( QByteArrayLiteral( "\xEF\xBB\xBF" ) ) )
    bytes.remove( 0, 3 );
  QStringDecoder decoder( QStringConverter::Utf8 );
  const QString text = decoder.decode( bytes );
  if ( decoder.hasError() )
    return errorResult( tr( "LandStar 측점 파일 문자 인코딩이 올바르지 않습니다. Android에서는 UTF-8 또는 Windows-949 파일을 선택해 주세요." ) );
  LandStarPointFile::Parsed parsed;
  const QString parseError = LandStarPointFile::parse( text, parsed );
  if ( !parseError.isEmpty() )
    return errorResult( parseError );
  int skipped = parsed.skipped;
  if ( !layer->crs().isValid() )
    return errorResult( tr( "현장객체 레이어의 좌표계가 올바르지 않아 측점을 저장하지 않았습니다." ) );

  const QString targetCrsAuthId = layer->crs().authid();
  QString sourceCrsAuthId = QStringLiteral( "EPSG:4326" );
  if ( !parsed.coordinatesAreWgs84 )
  {
    bool confirmationRead = false;
    const bool crsConfirmed = project && project->readBoolEntry(
                                                QStringLiteral( "MetaEngiMobileGIS" ),
                                                QStringLiteral( "/landstarCrsConfirmed" ),
                                                false,
                                                &confirmationRead );
    const QString confirmedAuthId = project ? project->readEntry(
                                                QStringLiteral( "MetaEngiMobileGIS" ),
                                                QStringLiteral( "/landstarCrsAuthId" ),
                                                QString() )
                                            : QString();
    if ( layer->crs().isGeographic() || !confirmationRead || !crsConfirmed || confirmedAuthId.isEmpty() )
      return errorResult( tr( "투영 N/E 측점의 좌표계 확인 정보가 없습니다. QGIS 플러그인에서 LandStar 작업 좌표계와 프로젝트 좌표계가 같은지 확인한 뒤 현장 ZIP을 다시 만들어 주세요." ) );
    if ( confirmedAuthId.compare( targetCrsAuthId, Qt::CaseInsensitive ) != 0 )
      return errorResult( tr( "확인된 LandStar 좌표계(%1)와 현장객체 좌표계(%2)가 달라 측점을 저장하지 않았습니다." ).arg( confirmedAuthId, targetCrsAuthId ) );
    sourceCrsAuthId = confirmedAuthId;
  }

  const int instrumentField = findField( layer, { QStringLiteral( "landstar_id" ) } );
  const int objectIdField = findField( layer, { QStringLiteral( "object_id" ) } );
  const int nameField = findField( layer, { QStringLiteral( "name" ) } );
  const int codeField = findField( layer, { QStringLiteral( "landstar_code" ), QStringLiteral( "code" ), QStringLiteral( "description" ), QStringLiteral( "desc" ), QStringLiteral( "category" ), QStringLiteral( "코드" ), QStringLiteral( "종류" ) } );
  const int northField = findField( layer, { QStringLiteral( "northing" ), QStringLiteral( "north" ), QStringLiteral( "n" ), QStringLiteral( "x_coord" ), QStringLiteral( "북ing" ) } );
  const int eastField = findField( layer, { QStringLiteral( "easting" ), QStringLiteral( "east" ), QStringLiteral( "e" ), QStringLiteral( "y_coord" ), QStringLiteral( "동ing" ) } );
  const int elevationField = findField( layer, { QStringLiteral( "elevation" ), QStringLiteral( "elev" ), QStringLiteral( "height" ), QStringLiteral( "z" ), QStringLiteral( "표고" ) } );
  const int fixField = findField( layer, { QStringLiteral( "fix_status" ), QStringLiteral( "fix" ), QStringLiteral( "solution" ), QStringLiteral( "quality" ), QStringLiteral( "고정상태" ) } );
  const int accuracyField = findField( layer, { QStringLiteral( "gps_accuracy_m" ), QStringLiteral( "hacc" ), QStringLiteral( "horizontal_accuracy" ), QStringLiteral( "accuracy" ), QStringLiteral( "수평정확도" ) } );
  const int timeField = findField( layer, { QStringLiteral( "surveyed_at" ), QStringLiteral( "survey_time" ), QStringLiteral( "measured_at" ), QStringLiteral( "측량시간" ) } );
  const int sourceField = findField( layer, { QStringLiteral( "source_device" ), QStringLiteral( "source" ), QStringLiteral( "자료출처" ) } );

  // A manual point may have exactly the same display name. In compact
  // projects, only re-import into records originally written by LandStar.
  const int idField = instrumentField >= 0 ? instrumentField : nameField;
  QHash<QString, QgsFeatureId> existingByName;
  QSet<QString> duplicateExistingNames;
  QSet<QgsFeatureId> existingMissingObjectId;
  QSet<QgsFeatureId> existingMissingName;
  if ( idField >= 0 )
  {
    QgsFeature existing;
    QgsFeatureRequest request;
    QgsAttributeList subsetOfAttributes { idField };
    if ( objectIdField >= 0 )
      subsetOfAttributes.append( objectIdField );
    if ( nameField >= 0 && nameField != idField )
      subsetOfAttributes.append( nameField );
    if ( instrumentField < 0 )
      subsetOfAttributes.append( sourceField );
    request.setSubsetOfAttributes( subsetOfAttributes );
    request.setFlags( Qgis::FeatureRequestFlag::NoGeometry );
    QgsFeatureIterator iterator = layer->getFeatures( request );
    while ( iterator.nextFeature( existing ) )
    {
      if ( instrumentField < 0 && existing.attribute( sourceField ).toString() != QLatin1String( "LandStar" ) )
        continue;
      const QString key = existing.attribute( idField ).toString().trimmed().toCaseFolded();
      if ( !key.isEmpty() )
      {
        if ( existingByName.contains( key ) )
          duplicateExistingNames.insert( key );
        else
          existingByName.insert( key, existing.id() );
      }
      if ( objectIdField >= 0 && existing.attribute( objectIdField ).toString().trimmed().isEmpty() )
        existingMissingObjectId.insert( existing.id() );
      if ( nameField >= 0 && existing.attribute( nameField ).toString().trimmed().isEmpty() )
        existingMissingName.insert( existing.id() );
    }
  }
  if ( !duplicateExistingNames.isEmpty() )
    return errorResult( tr( "기존 현장객체에 중복된 LandStar 측점명이 있어 안전하게 갱신할 수 없습니다. QGIS에서 중복 측점명을 먼저 정리하세요." ) );
  if ( layer->isEditCommandActive() )
    return errorResult( tr( "진행 중인 레이어 편집을 마친 뒤 측점 파일을 다시 열어 주세요." ) );

  QString auditError;
  const QString auditPath = preserveLandStarSource( auditBytes, info, project, &auditError );
  if ( project && !project->homePath().trimmed().isEmpty() && auditPath.isEmpty() )
    return errorResult( auditError );

  bool startedEditing = false;
  if ( !layer->isEditable() )
  {
    if ( !layer->startEditing() )
      return errorResult( tr( "대상 점 레이어의 편집을 시작하지 못했습니다." ) );
    startedEditing = true;
  }

  FeatureModel permissions;
  permissions.setCurrentLayer( layer );
  layer->beginEditCommand( tr( "LandStar 측점 가져오기" ) );
  const auto abortImport = [&]( const QString &message ) {
    layer->destroyEditCommand();
    if ( startedEditing )
      layer->rollBack();
    return errorResult( message );
  };
  int added = 0;
  int updated = 0;
  const bool layerHasZ = QgsWkbTypes::hasZ( layer->wkbType() );
  const QgsCoordinateReferenceSystem wgs84( QStringLiteral( "EPSG:4326" ) );
  const bool transformLonLat = parsed.coordinatesAreWgs84 && layer->crs() != wgs84;
  QgsCoordinateTransform coordinateTransform( wgs84, layer->crs(), project ? project->transformContext() : QgsCoordinateTransformContext() );

  for ( const LandStarPointFile::PointRecord &record : std::as_const( parsed.records ) )
  {
    QgsPointXY mapPoint( record.easting, record.northing );
    if ( transformLonLat )
    {
      try
      {
        mapPoint = coordinateTransform.transform( mapPoint );
      }
      catch ( QgsCsException & )
      {
        ++skipped;
        continue;
      }
    }
    if ( !std::isfinite( mapPoint.x() ) || !std::isfinite( mapPoint.y() ) )
    {
      ++skipped;
      continue;
    }

    QgsFeature feature( layer->fields() );
    if ( layerHasZ && record.elevationValid )
      feature.setGeometry( QgsGeometry( new QgsPoint( mapPoint.x(), mapPoint.y(), record.elevation ) ) );
    else
      feature.setGeometry( QgsGeometry::fromPointXY( mapPoint ) );

    const auto setValue = [&feature]( const int index, const QVariant &value ) {
      if ( index >= 0 && value.isValid() )
        feature.setAttribute( index, value );
    };
    QSet<int> fieldsToClearOnUpdate;
    setValue( instrumentField, record.name );
    if ( !record.code.isEmpty() )
      setValue( codeField, record.code );
    else if ( codeField >= 0 )
      fieldsToClearOnUpdate.insert( codeField );
    setValue( northField, record.northing );
    setValue( eastField, record.easting );
    if ( record.elevationValid )
      setValue( elevationField, record.elevation );
    if ( !record.fixStatus.isEmpty() )
      setValue( fixField, record.fixStatus );
    else
      setValue( fixField, QStringLiteral( "미제공" ) );
    if ( record.horizontalAccuracyValid )
      setValue( accuracyField, record.horizontalAccuracy );
    else if ( accuracyField >= 0 )
      fieldsToClearOnUpdate.insert( accuracyField );
    if ( !record.surveyedAt.isEmpty() )
      setValue( timeField, record.surveyedAt );
    else if ( timeField >= 0 )
      fieldsToClearOnUpdate.insert( timeField );
    setValue( sourceField, QStringLiteral( "LandStar" ) );

    const QString key = record.name.trimmed().toCaseFolded();
    const auto existingIt = existingByName.constFind( key );
    if ( idField >= 0 && !key.isEmpty() && existingIt != existingByName.constEnd() )
    {
      const QgsFeatureId featureId = existingIt.value();
      permissions.setFeature( layer->getFeature( featureId ) );
      if ( !allowUpdate || permissions.attributeEditingLocked() || permissions.geometryEditingLocked() )
        return abortImport( tr( "측점 '%1'의 좌표·속성 수정 권한이 없어 가져오기를 취소했습니다." ).arg( record.name ) );
      QgsGeometry updatedGeometry = feature.geometry();
      QgsAttributeMap changes;
      for ( int fieldIndex = 0; fieldIndex < feature.fields().count(); ++fieldIndex )
      {
        if ( feature.attribute( fieldIndex ).isValid() && !feature.attribute( fieldIndex ).isNull() )
          changes.insert( fieldIndex, feature.attribute( fieldIndex ) );
      }
      for ( const int fieldIndex : std::as_const( fieldsToClearOnUpdate ) )
        changes.insert( fieldIndex, QVariant() );
      if ( existingMissingObjectId.remove( featureId ) )
        changes.insert( objectIdField, QUuid::createUuid().toString( QUuid::WithoutBraces ) );
      if ( existingMissingName.remove( featureId ) )
        changes.insert( nameField, record.name );
      if ( !layer->changeGeometry( featureId, updatedGeometry, true ) || !layer->changeAttributeValues( featureId, changes, QgsAttributeMap(), true ) )
        return abortImport( tr( "측점 '%1'의 좌표·속성을 함께 저장하지 못해 가져오기를 취소했습니다." ).arg( record.name ) );
      ++updated;
    }
    else
    {
      setValue( objectIdField, QUuid::createUuid().toString( QUuid::WithoutBraces ) );
      setValue( nameField, record.name );
      permissions.setFeature( feature );
      if ( !allowNew || permissions.featureAdditionLocked() )
        return abortImport( tr( "측점 '%1'의 추가 권한이 없어 가져오기를 취소했습니다." ).arg( record.name ) );
      if ( !layer->addFeature( feature ) )
        return abortImport( tr( "측점 '%1'을 저장하지 못해 가져오기를 취소했습니다." ).arg( record.name ) );
      ++added;
    }
  }

  layer->endEditCommand();
  if ( startedEditing && !layer->commitChanges() )
  {
    const QString details = layer->commitErrors().join( QStringLiteral( "; " ) );
    layer->rollBack();
    return errorResult( tr( "LandStar 측점 저장에 실패했습니다: %1" ).arg( details ) );
  }
  layer->updateExtents();
  layer->triggerRepaint();
  if ( project )
    project->setDirty( true );

  return {
    { QStringLiteral( "ok" ), true },
    { QStringLiteral( "error" ), QString() },
    { QStringLiteral( "layerName" ), layer->name() },
    { QStringLiteral( "added" ), added },
    { QStringLiteral( "updated" ), updated },
    { QStringLiteral( "skipped" ), skipped },
    { QStringLiteral( "fixedQuality" ), parsed.fixedQuality },
    { QStringLiteral( "unverifiedQuality" ), parsed.unverifiedQuality },
    { QStringLiteral( "rejectedQuality" ), parsed.rejectedQuality },
    { QStringLiteral( "verifiedAccuracy" ), parsed.verifiedAccuracy },
    { QStringLiteral( "unverifiedAccuracy" ), parsed.unverifiedAccuracy },
    { QStringLiteral( "coordinateMode" ), parsed.coordinatesAreWgs84 ? QStringLiteral( "WGS84" ) : QStringLiteral( "PROJECTED" ) },
    { QStringLiteral( "sourceCrs" ), sourceCrsAuthId },
    { QStringLiteral( "targetCrs" ), targetCrsAuthId },
    { QStringLiteral( "auditPath" ), auditPath },
    { QStringLiteral( "path" ), filePath },
  };
}

QVariantMap SungsanSurveyBridge::exportCadText( QgsVectorLayer *layer, const QString &projectHomePath )
{
  if ( !layer || !layer->isValid() || QgsWkbTypes::geometryType( layer->wkbType() ) != Qgis::GeometryType::Point )
    return errorResult( tr( "CAD TXT를 만들 점 레이어를 선택해 주세요." ) );
  if ( projectHomePath.trimmed().isEmpty() )
    return errorResult( tr( "프로젝트 폴더를 확인하지 못했습니다." ) );

  QDir root( projectHomePath );
  if ( !root.mkpath( QStringLiteral( "CAD_TXT" ) ) )
    return errorResult( tr( "프로젝트 안에 CAD_TXT 폴더를 만들지 못했습니다." ) );
  const QString fileName = QStringLiteral( "MetaEngi_CAD_%1.txt" ).arg( QDateTime::currentDateTime().toString( QStringLiteral( "yyyyMMdd_HHmmss" ) ) );
  const QString outputPath = root.filePath( QStringLiteral( "CAD_TXT/%1" ).arg( fileName ) );

  QSaveFile file( outputPath );
  if ( !file.open( QIODevice::WriteOnly | QIODevice::Text ) )
    return errorResult( tr( "CAD TXT 출력 파일을 만들지 못했습니다." ) );
  QTextStream stream( &file );
  stream.setEncoding( QStringConverter::Utf8 );

  const int idField = findField( layer, { QStringLiteral( "landstar_id" ), QStringLiteral( "point_id" ), QStringLiteral( "point_name" ), QStringLiteral( "name" ), QStringLiteral( "object_id" ), QStringLiteral( "측점명" ), QStringLiteral( "객체명" ) } );
  const int codeField = findField( layer, { QStringLiteral( "landstar_code" ), QStringLiteral( "code" ), QStringLiteral( "description" ), QStringLiteral( "desc" ), QStringLiteral( "category" ), QStringLiteral( "코드" ), QStringLiteral( "종류" ) } );
  const int elevationField = findField( layer, { QStringLiteral( "elevation" ), QStringLiteral( "elev" ), QStringLiteral( "height" ), QStringLiteral( "z" ), QStringLiteral( "표고" ) } );

  int count = 0;
  QgsFeature feature;
  QgsFeatureIterator iterator = layer->getFeatures();
  while ( iterator.nextFeature( feature ) )
  {
    if ( !feature.hasGeometry() || feature.geometry().isEmpty() )
      continue;
    const QgsPoint point = feature.geometry().constGet()->vertexAt( QgsVertexId() );
    QString pointName = idField >= 0 ? feature.attribute( idField ).toString() : QString();
    if ( pointName.trimmed().isEmpty() )
      pointName = QStringLiteral( "P%1" ).arg( feature.id() );
    const QString code = codeField >= 0 ? feature.attribute( codeField ).toString() : QString();
    double elevation = point.z();
    if ( elevationField >= 0 && !feature.attribute( elevationField ).isNull() )
      elevation = feature.attribute( elevationField ).toDouble();
    if ( qIsNaN( elevation ) )
      elevation = 0.0;
    stream << cleanTextValue( pointName ) << ','
           << QString::number( point.y(), 'f', 3 ) << ','
           << QString::number( point.x(), 'f', 3 ) << ','
           << QString::number( elevation, 'f', 3 ) << ','
           << cleanTextValue( code ) << '\n';
    ++count;
  }
  if ( !file.commit() )
    return errorResult( tr( "CAD TXT 파일을 안전하게 저장하지 못했습니다." ) );

  return {
    { QStringLiteral( "ok" ), true },
    { QStringLiteral( "error" ), QString() },
    { QStringLiteral( "path" ), outputPath },
    { QStringLiteral( "count" ), count },
  };
}

QString SungsanSurveyBridge::returnPhotoSettings( QgsProject *project )
{
  QDomDocument doc;
  QDomElement root = doc.createElement( QStringLiteral( "photoExport" ) );
  doc.appendChild( root );
  const auto layers = project->layers<QgsVectorLayer *>();
  for ( QgsVectorLayer *layer : layers )
  {
    if ( !layer->isValid() || !layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/managedFieldPhotos" ) ).toBool() )
      continue;

    const auto fields = QJsonDocument::fromJson( layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldPhotoFields" ) ).toString().toUtf8() ).array();
    QDomElement entry = doc.createElement( QStringLiteral( "layer" ) );
    entry.setAttribute( QStringLiteral( "id" ), layer->id() );
    QSet<QString> seen;
    QStringList occupied;
    for ( const QJsonValue &field : fields )
    {
      const QString name = field.toString();
      const int index = layer->fields().indexFromName( name );
      if ( index < 0 || seen.contains( name ) )
        return QStringLiteral( "<invalid/>" );
      const QgsEditorWidgetSetup setup = layer->editorWidgetSetup( index );
      if ( setup.type() != QStringLiteral( "ExternalResource" ) )
        return QStringLiteral( "<invalid/>" );
      seen.insert( name );
      occupied << QStringLiteral( "coalesce(%1, '') <> ''" ).arg( QgsExpression::quotedColumnRef( name ) );
      QDomElement slot = doc.createElement( QStringLiteral( "field" ) );
      slot.setAttribute( QStringLiteral( "name" ), name );
      slot.setAttribute( QStringLiteral( "index" ), index );
      slot.setAttribute( QStringLiteral( "alias" ), layer->attributeAlias( index ) );
      slot.appendChild( QgsXmlUtils::writeVariant( setup.config(), doc ) );
      entry.appendChild( slot );
    }
    if ( fields.size() != 4 )
      return QStringLiteral( "<invalid/>" );
    QStringList photoNames;
    for ( const auto field : fields )
      photoNames << field.toString();
    if ( isDefaultFieldLayer( project, layer ) && layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/compactFieldFormV2" ) ).toBool()
         && isStockCompactForm( layer, photoNames ) )
    {
      QDomElement compact = doc.createElement( QStringLiteral( "managedForm" ) );
      for ( auto *tab : layer->editFormConfig().invisibleRootContainer()->children() )
      {
        QDomElement group = doc.createElement( QStringLiteral( "tab" ) );
        group.setAttribute( QStringLiteral( "name" ), tab->name() );
        for ( auto *item : static_cast<QgsAttributeEditorContainer *>( tab )->children() )
        {
          if ( item->type() == Qgis::AttributeEditorType::Field )
          {
            QDomElement field = doc.createElement( QStringLiteral( "field" ) );
            field.setAttribute( QStringLiteral( "name" ), item->name() );
            group.appendChild( field );
          }
        }
        compact.appendChild( group );
      }
      entry.appendChild( compact );
    }
    // The automatic survey preparation pass can inspect every CAD layer. Do not
    // modify those legacy forms unless a field photo is actually in use.
    if ( !layer->customProperty( QStringLiteral( "kr.co.metaengi.mobilegis/fieldObjects" ) ).toBool() )
    {
      QgsFeature used;
      QgsFeatureRequest request;
      request.setFilterExpression( occupied.join( QStringLiteral( " OR " ) ) ).setLimit( 1 ).setFlags( Qgis::FeatureRequestFlag::NoGeometry ).setNoAttributes();
      if ( !layer->getFeatures( request ).nextFeature( used ) )
        continue;
    }
    root.appendChild( entry );
  }
  return root.hasChildNodes() ? doc.toString( -1 ) : QString();
}
