// Modified for Meta Engineering GIS by Sungsan on 2026-08-11.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import QtMultimedia
import org.qgis
import org.qfield
import Theme
import ".."
import "ExternalResourceUtils.js" as ExternalResourceUtils

EditorWidgetBase {
  anchors.left: parent.left
  anchors.right: parent.right

  height: childrenRect.height + 4

  ExpressionEvaluator {
    id: rootPathEvaluator
    project: qgisProject
    feature: currentFeature
    layer: currentLayer
    appExpressionContextScopesGenerator: appScopesGenerator
  }

  readonly property bool hasCustomPhotoRoot: Number(config.RelativeStorage) === 2 && externalStorage.type === ""
  readonly property var rootBinding: ((config.PropertyCollection || {}).properties || {}).propertyRootPath
  readonly property bool hasManagedMixedRoot: hasCustomPhotoRoot && config.FieldGisPhotoRootMode === "legacyImagesV1"
      && !!rootBinding && rootBinding.active === true && Number(rootBinding.type) === 3 && !!rootBinding.expression
      && rootBinding.expression === config.FieldGisPhotoRootExpression
  property string prefixToRelativePath: {
    if (!qgisProject || !qgisProject.homePath)
      return "";
    let configuredRoot = "";
    if (hasCustomPhotoRoot) {
      const entry = rootBinding;
      // The desktop wrapper's mixed-path expression follows the old field
      // value. A new capture always belongs under the fixed configured root.
      if (!hasManagedMixedRoot && entry && entry.active !== false) {
        let expression = entry.expression || "";
        if (!expression && entry.field)
          expression = '"' + String(entry.field).replace(/"/g, '""') + '"';
        const result = expression ? rootPathEvaluator.evaluate(expression) : entry.val;
        if (result !== undefined && result !== null && !FeatureUtils.attributeIsNull(result))
          configuredRoot = String(result);
      }
      if (!configuredRoot)
        configuredRoot = config.DefaultRoot || "";
    }
    const path = FileUtils.resolveAttachmentPath(qgisProject.homePath, configuredRoot);
    return path.endsWith("/") ? path : path + "/";
  }

  function attachmentPath(name) {
    if (hasManagedMixedRoot && qgisProject && qgisProject.homePath)
      return FileUtils.resolveManagedPhotoPath(prefixToRelativePath, qgisProject.homePath, String(name));
    return FileUtils.resolveAttachmentPath(prefixToRelativePath, String(name));
  }

  property ResourceSource __resourceSource
  property ViewStatus __viewStatus

  // DocumentViewer enum values matching QgsExternalResourceWidget::DocumentViewerContent, check
  // https://github.com/qgis/QGIS/blob/6ca6cf1bab8e017355f7631115cf48bc3c6a4601/src/gui/qgsexternalresourcewidget.h#L72-L79
  enum DocumentViewer {
    DocumentFile,    // 0
    DocumentImage,   // 1
    DocumentWeb,     // 2
    DocumentAudio,   // 3
    DocumentVideo    // 4
  }

  property int documentViewer: config.DocumentViewer

  property bool isImage: false
  property bool isAudio: false
  property bool isVideo: false

  //to not break any binding of image.source
  property var currentValue: value
  onCurrentValueChanged: if (isLoaded) refreshAttachment()
  onPrefixToRelativePathChanged: if (isLoaded) refreshAttachment()
  onIsLoadedChanged: if (isLoaded) refreshAttachment()

  function refreshAttachment() {
    if (currentValue != undefined && currentValue !== '') {
      const attachment = String(currentValue);
      const isHttp = attachment.startsWith('http://') || attachment.startsWith('https://');
      const fullValue = isHttp ? attachment : attachmentPath(attachment);
      if (!isHttp && !FileUtils.fileExists(fullValue)) {
        prepareValue("");
        if (externalStorage.type != "") {
          if (config["StorageAuthConfigId"] !== "" && !AuthUtils.isAuthenticationConfigurationAvailable(config["StorageAuthConfigId"])) {
            const message = qsTr("The external storage's authentication configuration ID is missing, please insure it is imported into %1").arg(appName);
            if (appIsSungsan) {
              mainWindow.displayToast(message, "error");
            } else {
              mainWindow.displayToast(message, "error", qsTr("Learn more"), function () {
                Qt.openUrlExternally('https://docs.qfield.org/how-to/advanced-how-tos/authentication/');
              });
            }
          } else {
            const storageUrl = config["StorageUrl"] !== undefined ? config["StorageUrl"] : "";
            const normalizedUrl = storageUrl !== "" && !storageUrl.endsWith("/") ? storageUrl + "/" : storageUrl;
            externalStorage.fetch(normalizedUrl + value, config["StorageAuthConfigId"]);
            fetchingIndicator.running = true;
          }
        } else if (cloudProjectsModel.currentProject && cloudProjectsModel.currentProject.attachmentsOnDemandEnabled) {
          cloudProjectConnection.target = cloudProjectsModel.currentProject;
          cloudProjectConnection.downloadAttachmentFileName = value;
          cloudProjectsModel.currentProject.downloadAttachment(value);
          fetchingIndicator.running = true;
        }
      } else {
        prepareValue(fullValue);
      }
    } else {
      prepareValue("");
    }
  }

  property string audioSourcePath: ''
  function prepareValue(fullValue) {
    if (fullValue != "" && !config.UseLink) { // coercion needed
      const mimeType = FileUtils.mimeTypeName(fullValue);
      isImage = mimeType.startsWith("image/") && FileUtils.isImageMimeTypeSupported(mimeType);
      isAudio = mimeType.startsWith("audio/");
      isVideo = mimeType.startsWith("video/");
    } else {
      isImage = false;
      isAudio = false;
      isVideo = false;
    }

    if (isImage) {
      mediaFrame.height = 200;

      image.visible = true;
      image.opacity = 1;
      image.anchors.topMargin = 0;
      image.source = UrlUtils.fromString(fullValue);
      geoTagBadge.visible = true;
      geoTagBadge.hasGeoTag = ExifTools.hasGeoTag(fullValue);

      player.sourceUrl = '';
      player.firstFrameDrawn = false;

      audioSourcePath = '';
    } else if (isAudio) {
      mediaFrame.height = 148;

      image.visible = false;
      image.opacity = 0.5;
      image.source = '';
      geoTagBadge.visible = false;

      player.firstFrameDrawn = false;
      player.sourceUrl = UrlUtils.fromString(fullValue);

      audioSourcePath = fullValue;
      audioAnalyzer.analyze(player.sourceUrl);
    } else if (isVideo) {
      mediaFrame.height = 48;

      image.visible = false;
      image.opacity = 0.5;
      image.source = '';
      geoTagBadge.visible = false;

      player.firstFrameDrawn = false;
      player.sourceUrl = UrlUtils.fromString(fullValue);

      audioSourcePath = '';
    } else {
      mediaFrame.height = 48;

      image.source = '';
      image.visible = documentViewer == ExternalResource.DocumentImage;
      image.opacity = 0.15;
      geoTagBadge.visible = false;

      player.sourceUrl = '';
      player.firstFrameDrawn = false;

      audioSourcePath = '';
    }
  }

  ExternalStorage {
    id: externalStorage
    type: config["StorageType"] !== undefined ? config["StorageType"] : ""

    onFetchedContentChanged: {
      fetchingIndicator.running = false;
      prepareValue(fetchedContent);
    }

    onLastErrorChanged: {
      fetchingIndicator.running = false;
      mainWindow.displayToast(lastError, "error");
    }
  }

  ExpressionEvaluator {
    id: expressionEvaluator
    feature: currentFeature
    layer: currentLayer
    project: qgisProject
    appExpressionContextScopesGenerator: appScopesGenerator
    expressionText: ExternalResourceUtils.getAttachmentNaming(currentLayer, field.name)
  }

  ExpressionEvaluator {
    id: sungsanObjectNameEvaluator
    feature: currentFeature
    layer: currentLayer
    project: qgisProject
    appExpressionContextScopesGenerator: appScopesGenerator
    expressionText: {
      if (!currentLayer) {
        return "to_string($id)";
      }
      const fieldName = String(currentLayer.customProperty('kr.co.metaengi.mobilegis/photoObjectNameField') || "");
      return fieldName.length > 0 ? '"' + fieldName.replace(/"/g, '""') + '"' : "to_string($id)";
    }
  }

  function sungsanManagedPhotoFields() {
    if (!currentLayer) {
      return [];
    }
    const configuredFields = currentLayer.customProperty('kr.co.metaengi.mobilegis/fieldPhotoFields');
    if (Array.isArray(configuredFields)) {
      return configuredFields;
    }
    const serializedFields = String(configuredFields || "").trim();
    if (serializedFields.length === 0) {
      return [];
    }
    try {
      const parsedFields = JSON.parse(serializedFields);
      if (Array.isArray(parsedFields)) {
        return parsedFields;
      }
    } catch (error) {
      // Older projects stored QStringList as a comma-separated string.
    }
    return serializedFields.split(',').map(function(name) {
      return name.trim().replace(/^\[?\"?/, '').replace(/\"?\]?$/, '');
    });
  }

  function isSungsanManagedFieldPhoto() {
    return appIsSungsan && currentLayer
        && currentLayer.customProperty('kr.co.metaengi.mobilegis/managedFieldPhotos')
        && sungsanManagedPhotoFields().indexOf(field.name) !== -1;
  }

  function shouldPublishSungsanPhotoToGallery() {
    return isSungsanManagedFieldPhoto()
        && Boolean(currentLayer.customProperty('kr.co.metaengi.mobilegis/saveFieldPhotosToGallery'));
  }

  function commitSungsanManagedPhoto(path) {
    if (!path || !FileUtils.fileExists(attachmentPath(path))) {
      mainWindow.displayToast("사진 파일이 프로젝트 폴더에 없습니다. 다시 촬영해 주세요.", "error");
      return false;
    }
    // The old path may still be in the database until the form is saved, or
    // referenced by another feature. Updating the form must leave it intact.
    valueChangeRequested(path, false);
    return true;
  }

  AudioAnalyzer {
    id: audioAnalyzer
    barCount: 80
    onReady: bars => {
      audioWaveformRepeater.model = Array.from(bars);
    }
  }

  function getResourceFilePath() {
    return ExternalResourceUtils.getAttachmentFilePath(expressionEvaluator.evaluate(), documentViewer, FileUtils);
  }

  Label {
    id: linkField

    property bool hasValue: currentValue !== undefined && currentValue != ""
    property bool isVisible: hasValue && !isImage && !isAudio && !isVideo && !fetchingIndicator.running

    topPadding: 10
    bottomPadding: 10
    height: fontMetrics.height + 30
    visible: isVisible

    anchors.left: parent.left
    anchors.right: cameraButton.left
    color: {
      if ((!isEditable && isEditing) || isNull || isEmpty) {
        return Theme.mainTextDisabledColor;
      }
      return FileUtils.fileExists(attachmentPath(value)) ? Theme.mainColor : Theme.secondaryTextColor;
    }

    text: {
      if (isEmpty) {
        return qsTr("Empty");
      } else if (isNull) {
        return qsTr("NULL");
      }
      let fieldValue = qsTr('No Value');
      if (hasValue) {
        fieldValue = attachmentPath(currentValue);
        if (UrlUtils.isRelativeOrFileUrl(fieldValue)) {
          fieldValue = config.FullUrl ? fieldValue : FileUtils.fileName(fieldValue);
        }
        fieldValue = StringUtils.insertLinks(fieldValue);
      }
      return fieldValue;
    }

    font.pointSize: Theme.defaultFont.pointSize
    font.italic: !hasValue
    font.underline: FileUtils.fileExists(attachmentPath(value)) || FileUtils.fileExists(value)
    verticalAlignment: Text.AlignVCenter
    elide: Text.ElideMiddle

    MouseArea {
      anchors.fill: parent

      onClicked: {
        if (!value)
          return;
        if (!UrlUtils.isRelativeOrFileUrl(value)) {
          // matches `http://...` but not `file://...` paths
          Qt.openUrlExternally(value);
        } else if (FileUtils.fileExists(attachmentPath(value))) {
          __viewStatus = platformUtilities.open(attachmentPath(value), isEnabled, this);
        }
      }
    }
  }

  FontMetrics {
    id: fontMetrics
    font: linkField.font
  }

  Rectangle {
    id: mediaFrame
    width: parent.width - fileButton.width - cameraButton.width - cameraVideoButton.width - microphoneButton.width - (isEnabled ? 5 : 0)
    height: 48
    visible: !linkField.isVisible
    color: Theme.controlBorderColor
    radius: 5
    clip: true

    Rectangle {
      id: roundMask
      anchors.fill: parent
      anchors.margins: 1
      radius: mediaFrame.radius
      color: "white"
      visible: false
      layer.enabled: true
    }

    BusyIndicator {
      id: fetchingIndicator
      anchors.centerIn: parent
      anchors.margins: 5
      width: parent.height
      height: parent.height
      running: false
      visible: running
    }

    Image {
      id: image

      visible: false
      anchors.centerIn: parent
      width: isImage ? parent.width : 24
      height: isImage ? parent.height : 24
      opacity: 0.25
      autoTransform: true
      fillMode: Image.PreserveAspectFit
      horizontalAlignment: Image.AlignHCenter
      verticalAlignment: Image.AlignVCenter

      source: ''
      cache: false

      layer.enabled: true
      layer.effect: QfOpacityMask {
        maskSource: roundMask
      }

      Image {
        id: geoTagBadge
        property bool hasGeoTag: false
        visible: false
        anchors.bottom: image.bottom
        anchors.right: image.right
        anchors.rightMargin: 10
        anchors.bottomMargin: 12
        fillMode: Image.PreserveAspectFit
        width: 24
        height: 24
        source: hasGeoTag ? Theme.getThemeVectorIcon("ic_geotag_white_24dp") : Theme.getThemeVectorIcon("ic_geotag_missing_white_24dp")
        sourceSize.width: 24 * Screen.devicePixelRatio
        sourceSize.height: 24 * Screen.devicePixelRatio
      }

      QfDropShadow {
        anchors.fill: geoTagBadge
        visible: geoTagBadge.visible
        horizontalOffset: 0
        verticalOffset: 0
        radius: 6.0
        color: "#DD000000"
        source: geoTagBadge
      }
    }

    Item {
      id: audioWaveformArea
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.top: parent.top
      anchors.bottom: playerControls.visible ? playerControls.top : parent.bottom
      anchors.leftMargin: 12
      anchors.rightMargin: 12
      anchors.topMargin: 8
      anchors.bottomMargin: 4
      visible: isAudio && audioSourcePath !== ''
      clip: true

      Row {
        id: audioWaveformBars
        anchors.centerIn: parent
        width: parent.width
        height: parent.height * 0.65
        spacing: 2

        property int barCount: audioWaveformRepeater.count
        property real barWidth: (audioWaveformArea.width - (spacing * barCount)) / barCount

        Repeater {
          id: audioWaveformRepeater
          model: [0]

          Rectangle {
            width: audioWaveformBars.barWidth
            height: audioWaveformBars.height * modelData
            radius: 1.5
            anchors.verticalCenter: parent.verticalCenter
            color: {
              if (player.active && player.item && player.item.duration > 0 && index < (player.item.position / player.item.duration * audioWaveformBars.barCount)) {
                return Theme.mainColor;
              }
              return Theme.mainTextDisabledColor;
            }
            opacity: {
              if (player.active && player.item && player.item.duration > 0 && index < (player.item.position / player.item.duration * audioWaveformBars.barCount)) {
                return 0.9;
              }
              return 0.35;
            }
          }
        }
      }

      Rectangle {
        visible: player.active && player.item && player.item.duration > 0 && player.item.position > 0
        x: audioWaveformBars.x + audioWaveformBars.width * (player.active && player.item && player.item.duration > 0 ? player.item.position / player.item.duration : 0)
        y: 0
        width: 2
        height: parent.height
        radius: 1
        color: Theme.mainColor
      }
    }

    Loader {
      id: player
      active: isAudio || isVideo

      property url sourceUrl: ''
      property bool firstFrameDrawn: false

      anchors.left: parent.left
      anchors.top: parent.top

      width: parent.width
      height: isVideo ? parent.height - 54 : 0

      sourceComponent: Component {
        Video {
          visible: isVideo
          anchors.fill: parent

          muted: false
          volume: 1.0
          source: player.sourceUrl

          onHasVideoChanged: {
            mediaFrame.height = hasVideo ? 254 : 48;
            if (!player.firstFrameDrawn && hasVideo) {
              play();
            }
          }

          onDurationChanged: {
            positionSlider.to = duration / 1000;
            positionSlider.value = 0;
            if (!player.firstFrameDrawn && hasVideo) {
              play();
            }
          }

          onPositionChanged: {
            if (!player.firstFrameDrawn && playbackState === MediaPlayer.PlayingState) {
              player.firstFrameDrawn = true;
              if (hasVideo) {
                pause();
              }
            }
            positionSlider.value = position / 1000;
          }
        }
      }
    }

    MouseArea {
      enabled: mediaFrame.visible
      width: parent.width
      height: playerControls.visible ? player.height - 54 : image.height

      onClicked: {
        if (FileUtils.fileExists(attachmentPath(value))) {
          platformUtilities.requestStoragePermission();
          __viewStatus = platformUtilities.open(attachmentPath(value), isEnabled, this);
        }
      }
    }

    QfToolButton {
      id: sketchButton
      anchors.top: image.top
      anchors.right: image.right
      visible: image.source !== '' && image.status === Image.Ready && isEnabled

      round: true
      iconSource: Theme.getThemeVectorIcon("ic_freehand_white_24dp")
      iconColor: Theme.toolButtonColor
      bgcolor: Theme.toolButtonBackgroundSemiOpaqueColor

      onClicked: {
        sketcherConnection.enabled = true;
        sketcher.loadImage(image.source);
        sketcher.open();
      }
    }

    QfToolButton {
      id: deletePhotoButton
      anchors.top: image.top
      anchors.right: sketchButton.left
      anchors.rightMargin: 4
      visible: image.source !== '' && image.status === Image.Ready && isEnabled && isSungsanManagedFieldPhoto()

      round: true
      iconSource: Theme.getThemeVectorIcon("ic_delete_forever_white_24dp")
      iconColor: "#ffffff"
      bgcolor: "#c74444"

      onClicked: deletePhotoDialog.open()
    }

    Connections {
      id: sketcherConnection
      target: sketcher
      enabled: false

      function onFinished(path) {
        const filepath = StringUtils.replaceFilenameTags(getResourceFilePath(), path);
        platformUtilities.renameFile(path, prefixToRelativePath + filepath);

        // In order to insure an edited image gets refreshed in the feature form, reset the source
        image.source = '';
        image.source = UrlUtils.fromString(prefixToRelativePath + filepath);
        valueChangeRequested(filepath, false);
        enabled = false;
      }

      function onCancelled() {
        enabled = false;
      }
    }

    RowLayout {
      id: playerControls

      visible: player.active && player.item && player.item.duration > 0

      anchors.left: parent.left
      anchors.bottom: parent.bottom
      anchors.leftMargin: 5
      anchors.rightMargin: 5
      width: parent.width - 10

      QfToolButton {
        id: playButton

        iconSource: player.active && player.item.playbackState === MediaPlayer.PlayingState ? Theme.getThemeVectorIcon('ic_pause_black_24dp') : Theme.getThemeVectorIcon('ic_play_black_24dp')
        iconColor: Theme.mainTextColor
        bgcolor: "transparent"

        onClicked: {
          if (player.item.playbackState === MediaPlayer.PlayingState) {
            player.item.pause();
          } else {
            player.item.play();
          }
        }
      }

      Slider {
        id: positionSlider
        Layout.fillWidth: true

        from: 0
        to: 0

        enabled: to > 0

        onMoved: {
          player.item.seek(value * 1000);
        }
      }

      Label {
        id: durationLabel
        Layout.preferredWidth: durationLabelMetrics.boundingRect('00:00:00').width
        Layout.rightMargin: 14

        color: player.active && player.item.playbackState === MediaPlayer.PlayingState ? Theme.mainTextColor : Theme.mainTextDisabledColor
        font: Theme.tipFont
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter

        text: {
          if (player.active && player.item.duration > 0) {
            let seconds = Math.ceil(player.item.duration / 1000);
            let hours = Math.floor(seconds / 60 / 60) + '';
            seconds -= hours * 60 * 60;
            let minutes = Math.floor(seconds / 60) + '';
            seconds = (seconds - minutes * 60) + '';
            return hours.padStart(2, '0') + ':' + minutes.padStart(2, '0') + ':' + seconds.padStart(2, '0');
          } else {
            return '-';
          }
        }
      }

      FontMetrics {
        id: durationLabelMetrics
        font: durationLabel.font
      }
    }
  }

  QfToolButton {
    id: cameraButton
    width: visible ? 48 : 0
    height: 48

    // QField has historically handled no viewer type as image, let's carry that on
    visible: documentViewer == ExternalResource.DocumentImage && isEnabled

    anchors.right: cameraVideoButton.left
    anchors.top: parent.top

    iconSource: Theme.getThemeVectorIcon("ic_camera_photo_black_24dp")
    iconColor: Theme.mainTextColor
    bgcolor: "transparent"

    onClicked: capturePhoto()
  }

  QfToolButton {
    id: cameraVideoButton
    width: visible ? 48 : 0
    height: 48

    visible: documentViewer == ExternalResource.DocumentVideo && isEnabled

    anchors.right: microphoneButton.left
    anchors.top: parent.top

    iconSource: Theme.getThemeVectorIcon("ic_camera_video_black_24dp")
    iconColor: Theme.mainTextColor
    bgcolor: "transparent"

    onClicked: captureVideo()
  }

  QfToolButton {
    id: microphoneButton
    width: visible ? 48 : 0
    height: 48

    visible: documentViewer == ExternalResource.DocumentAudio && isEnabled

    anchors.right: fileButton.left
    anchors.top: parent.top

    iconSource: Theme.getThemeVectorIcon("ic_microphone_black_24dp")
    iconColor: Theme.mainTextColor
    bgcolor: "transparent"

    onClicked: captureAudio()
  }

  QfToolButton {
    id: fileButton
    width: visible ? 48 : 0
    height: 48

    visible: platformUtilities.capabilities & PlatformUtilities.FilePicker && documentViewer == ExternalResource.DocumentFile && isEnabled

    anchors.right: parent.right
    anchors.top: parent.top

    iconSource: Theme.getThemeVectorIcon("ic_file_black_24dp")
    iconColor: Theme.mainTextColor
    bgcolor: "transparent"

    onClicked: attachFile()
  }

  Loader {
    id: audioRecorderLoader
    sourceComponent: audioRecorderComponent
    active: false
  }

  Loader {
    id: cameraLoader
    property bool isVideo: false
    sourceComponent: cameraComponent
    active: false
  }

  Component {
    id: audioRecorderComponent

    QFieldAudioRecorder {
      z: 10000
      visible: false

      Component.onCompleted: {
        open();
      }

      onFinished: path => {
        const filepath = StringUtils.replaceFilenameTags(getResourceFilePath(), path);
        platformUtilities.renameFile(path, prefixToRelativePath + filepath);
        valueChangeRequested(filepath, false);
        close();
      }

      onCanceled: {
        close();
      }

      onClosed: {
        audioRecorderLoader.active = false;
      }
    }
  }

  Component {
    id: cameraComponent

    QFieldCamera {
      id: qfieldCamera
      visible: false

      managedFieldCapture: isSungsanManagedFieldPhoto()
      allowCaptureModeToggle: !managedFieldCapture

      Component.onCompleted: {
        qfieldCamera.state = isVideo ? 'VideoCapture' : 'PhotoCapture';
        open();
      }

      onFinished: path => {
        const preferredPath = StringUtils.replaceFilenameTags(getResourceFilePath(), path);
        const maximumSize = iface.readProjectNumEntry("qfieldsync", "maximumImageWidthHeight", 0);
        if (managedFieldCapture) {
          const nameInRoot = hasCustomPhotoRoot ? FileUtils.fileName(preferredPath, true) : preferredPath;
          const result = FileUtils.storeCapturedPhoto(path, prefixToRelativePath, nameInRoot);
          if (!result.ok) {
            mainWindow.displayToast("사진 저장 실패: " + result.error, "error");
            return;
          }
          const finalPhotoPath = result.path;
          const finalPhotoName = FileUtils.fileName(finalPhotoPath, true);
          if (maximumSize > 0) {
            FileUtils.restrictImageSize(finalPhotoPath, maximumSize);
          }
          if (!FileUtils.addImageNameBoard(finalPhotoPath, finalPhotoName)) {
            // Only this attempt's new copy is disposable. Keep the verified
            // shutter file in the preview for a retry without taking it again.
            FileUtils.deleteFiles([finalPhotoPath]);
            mainWindow.displayToast("촬영 사진을 읽거나 사진명 표지를 저장하지 못했습니다. 다시 저장해 주세요.", "error");
            return;
          }
          const publishToGallery = shouldPublishSungsanPhotoToGallery();
          if (!commitSungsanManagedPhoto(result.relativePath)) {
            return;
          }
          if (publishToGallery && Qt.platform.os === "android"
              && !platformUtilities.publishImageToGallery(finalPhotoPath, finalPhotoName)) {
            mainWindow.displayToast("프로젝트 사진은 저장했습니다. 갤러리 저장 권한과 경로를 확인해 주세요.", "warning");
          }
        } else {
          const destinationPath = prefixToRelativePath + preferredPath;
          platformUtilities.renameFile(path, destinationPath);
          if (!cameraLoader.isVideo && maximumSize > 0) {
            FileUtils.restrictImageSize(destinationPath, maximumSize);
          }
          valueChangeRequested(preferredPath, false);
        }
        close();
      }

      onCanceled: {
        close();
      }
      onClosed: cameraLoader.active = false
    }
  }

  Connections {
    target: __resourceSource
    function onResourceReceived(path) {
      if (path) {
        const maximumWidhtHeight = iface.readProjectNumEntry("qfieldsync", "maximumImageWidthHeight", 0);
        if (maximumWidhtHeight > 0) {
          FileUtils.restrictImageSize(attachmentPath(path), maximumWidhtHeight);
        }
        if (isSungsanManagedFieldPhoto()) {
          commitSungsanManagedPhoto(path);
        } else {
          valueChangeRequested(path, false);
        }
      }
    }
  }

  Connections {
    target: __viewStatus

    function onFinished() {
      if (isImage) {
        // In order to make sure the image shown reflects edits, reset the source
        const imageSource = image.source;
        image.source = '';
        image.source = imageSource;
      }
    }

    function onStatusReceived(statusText) {
      if (statusText !== "") {
        displayToast(qsTr("Cannot handle this file type"), 'error');
      }
    }
  }

  QtObject {
    id: dummyTarget
  }
  Connections {
    id: cloudProjectConnection
    ignoreUnknownSignals: true
    target: dummyTarget

    property string downloadAttachmentFileName: ""

    function onDownloadAttachmentFinished(fileName, errorString) {
      if (downloadAttachmentFileName === fileName) {
        if (errorString !== "") {
          displayToast(qsTr("QFieldCloud on-demand attachment error: ") + errorString, 'error');
        } else {
          prepareValue(attachmentPath(fileName));
        }
        cloudProjectConnection.target = dummyTarget;
        fetchingIndicator.running = false;
      }
    }
  }

  function attachFile() {
    Qt.inputMethod.hide();
    platformUtilities.requestStoragePermission();
    const filepath = getResourceFilePath();
    if (documentViewer == ExternalResource.DocumentAudio) {
      __resourceSource = platformUtilities.getFile(qgisProject.homePath + '/', filepath, "audio/*", this);
    } else {
      __resourceSource = platformUtilities.getFile(qgisProject.homePath + '/', filepath, "*/*", this);
    }
  }

  function attachGallery() {
    Qt.inputMethod.hide();
    platformUtilities.requestStoragePermission();
    const filepath = getResourceFilePath();
    if (documentViewer == ExternalResource.DocumentVideo) {
      __resourceSource = platformUtilities.getGalleryVideo(qgisProject.homePath + '/', filepath, this);
    } else {
      __resourceSource = platformUtilities.getGalleryPicture(qgisProject.homePath + '/', filepath, this);
    }
  }

  function capturePhoto() {
    Qt.inputMethod.hide();
    if (appIsSungsan && currentLayer && !isSungsanManagedFieldPhoto()
        && ["photo_near", "photo_far", "photo_other", "photo_other_2", "ss_photo4"].indexOf(field.name) !== -1
        && mainWindow.sungsanRequiresManagedPhotos(currentLayer)) {
      const prepared = mainWindow.sungsanPrepareFieldPhotoLayer(currentLayer, true);
      if (!prepared || !prepared.prepared || !isSungsanManagedFieldPhoto()) {
        mainWindow.displayToast("현장사진 칸을 준비하지 못했습니다. 레이어의 편집 상태를 확인한 후 다시 촬영해 주세요.", "warning");
        return;
      }
    }
    if (isSungsanManagedFieldPhoto()) {
      const objectName = sungsanObjectNameEvaluator.evaluate();
      if (objectName === undefined || objectName === null || FeatureUtils.attributeIsNull(objectName) || String(objectName).trim().length === 0) {
        mainWindow.displayToast("객체명이 비어 있어 내부 객체 ID로 사진 이름을 만듭니다.", "info");
      }

      // Always use the in-app camera for managed field photos. Vendor camera
      // activities can return portrait pixels without an EXIF orientation tag
      // after a landscape capture, which cannot be repaired during ZIP
      // export. QFieldCamera records the viewport orientation at shutter time.
      cameraLoader.isVideo = false;
      cameraLoader.active = true;
      return;
    }
    if (platformUtilities.capabilities & PlatformUtilities.NativeCamera && settings.valueBool("nativeCamera2", true)) {
      let filepath = getResourceFilePath();
      // Pictures taken by cameras will always be JPG
      filepath = filepath.replace('{extension}', 'jpg');
      __resourceSource = platformUtilities.getCameraPicture(qgisProject.homePath + '/', filepath, FileUtils.fileSuffix(filepath), this);
    } else {
      platformUtilities.createDir(qgisProject.homePath, 'DCIM');
      cameraLoader.isVideo = false;
      cameraLoader.active = true;
    }
  }

  function captureVideo() {
    Qt.inputMethod.hide();
    if (platformUtilities.capabilities & PlatformUtilities.NativeCamera && settings.valueBool("nativeCamera2", true)) {
      let filepath = getResourceFilePath();
      // Video taken by cameras will always be MP4
      filepath = filepath.replace('{extension}', 'MP4');
      __resourceSource = platformUtilities.getCameraVideo(qgisProject.homePath + '/', filepath, FileUtils.fileSuffix(filepath), this);
    } else {
      platformUtilities.createDir(qgisProject.homePath, 'DCIM');
      cameraLoader.isVideo = true;
      cameraLoader.active = true;
    }
  }

  function captureAudio() {
    Qt.inputMethod.hide();
    audioRecorderLoader.active = true;
  }

  QfDialog {
    id: deletePhotoDialog
    parent: mainWindow.contentItem
    title: "현장사진 삭제"

    Label {
      width: parent.width
      wrapMode: Text.WordWrap
      text: "현재 객체의 이 칸에서 사진 연결을 해제할까요? 원본 사진은 프로젝트에 보관됩니다."
    }

    onAccepted: {
      valueChangeRequested("", false);
      prepareValue("");
      mainWindow.displayToast("사진 연결을 해제했습니다.");
      visible = false;
    }

    onRejected: visible = false
  }

  Component.onCompleted: {
    menu.addItem(capturePhotoMenuItem);
    menu.addItem(captureVideoMenuItem);
    menu.addItem(captureAudioMenuItem);
    menu.addItem(separatorGalleryItem);
    if (platformUtilities.capabilities & PlatformUtilities.FilePicker) {
      menu.addItem(attachFileMenuItem);
    }
    menu.addItem(attachGalleryMenuItem);
    menu.addItem(separatorDrawingItem);
    menu.addItem(attachDrawingMenuItem);
    hasMenu = true;
  }

  Item {
    visible: false

    MenuItem {
      id: capturePhotoMenuItem
      text: qsTr('Take a photo')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_camera_photo_black_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: capturePhoto()
    }

    MenuItem {
      id: captureVideoMenuItem
      text: qsTr('Take a video')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_camera_video_black_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: captureVideo()
    }

    MenuItem {
      id: captureAudioMenuItem
      text: qsTr('Record an audio clip')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_microphone_black_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: captureAudio()
    }

    MenuSeparator {
      id: separatorGalleryItem
      width: parent.width
    }

    MenuItem {
      id: attachGalleryMenuItem
      text: qsTr('Attach a gallery item')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_gallery_black_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: attachGallery()
    }

    MenuItem {
      id: attachFileMenuItem
      text: qsTr('Attach a file')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_file_black_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: attachFile()
    }

    MenuSeparator {
      id: separatorDrawingItem
      width: parent.width
    }

    MenuItem {
      id: attachDrawingMenuItem
      text: qsTr('Draw a sketch')

      font: Theme.defaultFont
      icon.source: Theme.getThemeVectorIcon("ic_freehand_white_24dp")
      height: 48
      leftPadding: Theme.menuItemLeftPadding

      onTriggered: {
        sketcherConnection.enabled = true;
        sketcher.clear();
        sketcher.open();
      }
    }
  }
}
