/*global enyo, preware */
/*jslint sloppy: true */

enyo.kind({
    name: "preware.PackageDisplay",
    kind: "FittableRows",

    published: {
        currentPackage: {}
    },

    components: [
        {
            kind: "Signals",
            onPackageRefresh: "handlePackageRefresh",
            onBackendSimpleMessage: "processSimpleMessage",
            onPackageProgressMessage: "processProgressMessage",
            onPackageActionMessage: "processActionMessage",
            onDismissMessages: "hideMessages"
        },
		{name: "openService", kind: "enyo.PalmService", service: "palm://com.palm.applicationManager/", method: "open", onError: "openError"},
        {
            kind: "onyx.Toolbar",
            components: [
                {name: "PackageIcon", kind: "Image", style: "height: 100%; margin-right: 8px;", onerror: "iconError"},
                {name: "PackageTitle", style: "display: inline-block; position: absolute;", content: "Package"}
            ]
        },
        {
            kind: "Scroller",
            classes: "enyo-fill",
            horizontal: "hidden",
            touch: true,
            fit: true,
            components: [
                {
                    //padding here, not on the scroller: content narrower than the scroller
                    //makes it slide sideways while dragging.
                    style: "padding: 10px 12px 80px 12px; display: block; color: white",
                    fit: true,
                    components: [
                        {tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Description")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageDescription", allowHtml: true},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Homepage")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					//a URL from the feed: shown as text, not HTML
               					{name: "PackageHomepage", ontap: "homepageTap"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Maintainer")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageMaintainer", allowHtml: true, ontap: "maintainerTap"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Version")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageVersion"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Last Updated")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageLastUpdated"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Download Size")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageDownloadSize"},
                			]},
                		]},
                		{name: "PackageInstalledVersionGroupbox", tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Installed Version")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageInstalledVersion"},
                			]},
                		]},
                		{name: "PackageInstalledDateGroupbox", tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Installed")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageInstalledDate"},
                			]},
                		]},
                		{name: "PackageInstalledSizeGroupbox", tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Installed Size")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageInstalledSize"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("ID")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageID"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("License")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageLicense"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Type")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageType"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Category")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageCategory"},
                			]},
                		]},
                		{tag: "div", classes: "webosstyle-groupbox", components: [
                        	{tag: "div", classes: "webosstyle-groupbox-header", content: $L("Feed")},
                			{tag: "div", classes: "webosstyle-groupbox-body-single", style: "width: 100%", components:[
               					{name: "PackageFeed"},
                			]},
                		]}
                    ]
                }
            ]
        },
        {
            name: "SimpleMessage",
            kind: "Toast",
            //as tall as the message: an install error can be several lines
            style: "height: auto;",
            //its own layer, like the scroller in it: the TouchPad's WebKit does not
            //draw a scrolling layer inside a moving one that is not.
            accelerated: true,
            components: [
                {name: "SimpleMessageScroller", kind: "enyo.Scroller", horizontal: "hidden", touch: true, maxHeight: "220px", components: [
                    {
                        name: "SimpleMessageContent",
                        style: "display: block; font-size: 14pt; white-space: normal; word-wrap: break-word;",
                        allowHtml: true,
                        content: "Message<br>I am a fish."
                    }
                ]},
                {kind: "onyx.Button", classes: "onyx-blue", style: "display: block; width: 100%; margin-top: 4px;", content: "OK", ontap: "hideSimpleMessage"}
            ]
        },
        //a question with several answers (e.g. the package needs other packages),
        //like the original Preware's action message. See displayActionMessage.
        {
            name: "ActionMessage",
            kind: "Toast",
            style: "height: auto; padding-bottom: 10px;",
            components: [
                {
                    name: "ActionMessageContent",
                    style: "display: block; font-size: 14pt; padding: 4px 8px; white-space: normal; word-wrap: break-word;",
                    allowHtml: true,
                    content: "Message<br>I am a fish."
                },
                {name: "ActionButtons"}
            ]
        },
        {
            name: "ProgressMessage",
            kind: "Toast",
            style: "height: 256px;",
            components: [
                {
                    name: "ProgressMessageContent",
                    style: "display: block; font-size: 14pt; height: 132px; margin-top: 8px;",
                    allowHtml: true,
                    content: "Message<br>I am a fish."
                },
                {kind: "onyx.Spinner", classes: "onyx-light"}
            ]
        },
        {
            kind: "GrabberToolbar",
            //style: "position: absolute; bottom: 0; width: 100%;",
            style: "position: relative;",
            //no grabber here: it covered the first button. The list is next to the
            //details, or the back gesture goes back.
            showGrabber: false,
            components: [
                {name: "InstallButton", kind: "onyx.Button", classes: "onyx-affirmative", showing: false, content: "Install", ontap: "installTapped"},
                {name: "UpdateButton", kind: "onyx.Button", classes: "onyx-affirmative", showing: false, content: "Update", ontap: "updateTapped"},
                {name: "RemoveButton", kind: "onyx.Button", showing: false, content: "Remove", ontap: "removeTapped"},
                {name: "LaunchButton", kind: "onyx.Button", classes: "onyx-blue", showing: false, content: "Launch", ontap: "launchTapped"}
            ]
        },
        //Remove of an installed package that is also in the Saved Package List.
        //Tapping outside cancels.
        {name: "RemoveChoiceDialog", kind: "Preware.ChoiceDialog", autoDismiss: true, title: $L("Remove from Saved or Uninstall?"),
            okLabel: $L("Saved Only"), cancelLabel: $L("Uninstall"), onAction: "removeFromSavedChosen", onDismiss: "uninstallChosen"}
    ],


    //handlers:
    iconError: function (inSender) {
        //remembered: setting the same src again does not fire another error
        this.failedIcon = inSender.getSrc();
        inSender.hide();
        return true;
    },
    launchTapped: function () {
        this.currentPackage.launch();
    },
    installTapped: function () {
        this.currentPackage.doInstall();
    },
    updateTapped: function () {
        this.currentPackage.doUpdate();
    },
    //Remove uninstalls, or takes the package off the Saved Package List when it is
    //only there. When it is both, ask which.
    removeTapped: function () {
        if (!this.currentPackage.isInstalled) {
            this.currentPackage.unsave();
        } else if (this.currentPackage.isInSavedList) {
            this.$.RemoveChoiceDialog.set("body", enyo.dom.escape(this.currentPackage.title) + " " +
                $L("is also in the Saved Package List."));
            this.$.RemoveChoiceDialog.show();
        } else {
            this.currentPackage.doRemove();
        }
    },
    removeFromSavedChosen: function () {
        this.$.RemoveChoiceDialog.hide();
        this.currentPackage.unsave();
    },
    uninstallChosen: function () {
        this.$.RemoveChoiceDialog.hide();
        this.currentPackage.doRemove();
    },
    
    /** Opens every maintainer URL found. Realistically, will there ever be more than one? */
    maintainerTap: function () {
    	var i, maintainer = this.currentPackage.maintainer || [];
    	for (i=0; i<maintainer.length; ++i) {
    		if (maintainer[i].url) {
                var mailToTarget = 'mailto:' + maintainer[i].url + '?subject=' + this.currentPackage.title;
    			this.$.openService.send({target: mailToTarget});
    		}
    	}
    },
    homepageTap: function () {
		if (this.currentPackage.homepage) {
			this.$.openService.send({target: this.currentPackage.homepage});
		}
    },
    openError: function (inSender, inError) {
    	this.error(inError);
    },
    
    handlePackageRefresh: function () {
        if (this.currentPackage && this.currentPackage.title) {
            this.updateCurrentPackage(this.currentPackage.title);
            this.refreshPackageDisplay();
        }
    },

    //handlers for messages:
    processSimpleMessage: function (inSender, inEvent) {
        this.displaySimpleMessage(inEvent.message.message ? inEvent.message.message : inEvent.message);
    },
    displaySimpleMessage: function (inMessage) {
        this.hideProgressMessage();
        this.hideActionMessage();

        this.$.SimpleMessageContent.setContent(inMessage);
        this.$.SimpleMessageScroller.setScrollTop(0);
        if (this.$.SimpleMessage.value !== this.$.SimpleMessage.min) {
            this.$.SimpleMessage.animateToMin();
        }
    },
    hideSimpleMessage: function () {
        this.$.SimpleMessage.animateToMax();
    },
    processProgressMessage: function (inSender, inEvent) {
        this.displayProgressMessage(inEvent);
    },
    displayProgressMessage: function (inEvent) {
        this.hideSimpleMessage();
        this.hideActionMessage();

        this.$.ProgressMessageContent.setContent(inEvent.message);
        if (this.$.ProgressMessage.value !== this.$.ProgressMessage.min) {
            this.$.ProgressMessage.animateToMin();
        }
    },
    hideProgressMessage: function () {
        this.$.ProgressMessage.animateToMax();
    },
    //inEvent: {pkg, message, choices: [{label, value, classes}], callback(value)}.
    //The details show the package the question is about.
    processActionMessage: function (inSender, inEvent) {
        if (inEvent.pkg && inEvent.pkg !== this.currentPackage) {
            this.setCurrentPackage(inEvent.pkg);
        }
        this.displayActionMessage(inEvent);
    },
    displayActionMessage: function (inEvent) {
        var i, c;
        this.hideSimpleMessage();
        this.hideProgressMessage();
        this.answerActionMessage("cancel"); //an older question still open

        this.$.ActionMessageContent.setContent(inEvent.message);
        this.$.ActionButtons.destroyClientControls();
        for (i = 0; i < inEvent.choices.length; i += 1) {
            c = inEvent.choices[i];
            this.$.ActionButtons.createComponent({kind: "onyx.Button", value: c.value,
                classes: c.classes || "",
                style: "display: block; width: 100%; margin-top: 10px;", content: c.label,
                ontap: "actionButtonTapped"}, {owner: this});
        }
        this.$.ActionButtons.render();
        this.actionCallback = inEvent.callback;
        if (this.$.ActionMessage.value !== this.$.ActionMessage.min) {
            this.$.ActionMessage.animateToMin();
        }
    },
    actionButtonTapped: function (inSender) {
        this.answerActionMessage(inSender.value);
        return true;
    },
    //hides the question and gives the answer to whoever asked.
    answerActionMessage: function (value) {
        var callback = this.actionCallback;
        this.actionCallback = null;
        this.hideActionMessage();
        if (callback) {
            callback(value);
        }
    },
    hideActionMessage: function () {
        if (this.$.ActionMessage.value !== this.$.ActionMessage.max) {
            this.$.ActionMessage.animateToMax();
        }
    },
    //another package: a question about the one before is cancelled.
    currentPackageChanged: function () {
        this.answerActionMessage("cancel");
        this.refreshPackageDisplay();
    },
    hideMessages: function() {
        this.hideSimpleMessage();
        this.answerActionMessage("cancel");
        this.hideProgressMessage();
    },

    //public functions:
    selectPackage: function (title) {
        this.updateCurrentPackage(title);
        this.refreshPackageDisplay();
    },

    //auxillary functions:
    updateCurrentPackage: function (inTitle) {
        var i, pkg;
        for (i = 0; i < preware.PackagesModel.packages.length; i += 1) {
            pkg = preware.PackagesModel.packages[i];
            if (pkg.title === inTitle) {
                this.currentPackage = pkg;
                break;
            }
        }
    },
    refreshPackageDisplay: function () {
		this.$.PackageTitle.setContent(this.currentPackage.title);
        this.$.PackageIcon.setSrc(this.currentPackage.icon || "");
        this.$.PackageIcon.setShowing(!!this.currentPackage.icon && this.currentPackage.icon !== this.failedIcon);
        this.setField("PackageDescription", this.currentPackage.description);
        this.setField("PackageHomepage", this.currentPackage.homepage);
        
        //a package can come without any maintainer (false)
        this.setField("PackageMaintainer", (this.currentPackage.maintainer || []).map(function (currentValue) {
        	return currentValue.url ? currentValue.name + ' (' + currentValue.url + ')': currentValue.name;
        }).join('<br><br>'));
        
        this.setField("PackageVersion", this.currentPackage.version ? this.currentPackage.version : this.currentPackage.Version);
        
        // Seconds since 1970 from the feed; a feed without one gives none (or 0,
        // which showed as "Thu Jan 01 1970"): hide the field then, as setField does.
        var updateSeconds = parseInt(this.currentPackage.date, 10);
        if (!(updateSeconds > 0) && this.currentPackage.Source && this.currentPackage.Source !== "") {
            try {
                updateSeconds = parseInt(JSON.parse(this.currentPackage.Source).LastUpdated, 10);
            } catch (e) {
                updateSeconds = NaN;
            }
        }
        this.setField("PackageLastUpdated", updateSeconds > 0 ? new Date(updateSeconds * 1000).toDateString() : null);
        this.$.PackageDownloadSize.setContent(this.humanFileSize(this.currentPackage.size, true));
        
        if (this.currentPackage.versionInstalled != undefined)
        {
        	this.$.PackageInstalledVersionGroupbox.show();
			this.$.PackageInstalledVersion.setContent(this.currentPackage.versionInstalled);
        }
        else
        {
           	this.$.PackageInstalledVersionGroupbox.hide();
        }
        
        if (this.currentPackage.dateInstalled)
        {
        	this.$.PackageInstalledDateGroupbox.show();
			this.$.PackageInstalledDate.setContent(new Date(parseInt(this.currentPackage.dateInstalled + "000")).toDateString());
        }
        else
        {
        	this.$.PackageInstalledDateGroupbox.hide();
        }
        
        if (this.currentPackage.sizeInstalled)
        {
           	this.$.PackageInstalledSizeGroupbox.show();
			this.$.PackageInstalledSize.setContent(this.humanFileSize(this.currentPackage.sizeInstalled * 1000, true));
        }
        else
        {
       		this.$.PackageInstalledSizeGroupbox.hide();
        }
        
        
        this.setField("PackageID", this.currentPackage.pkg);
        this.setField("PackageLicense", this.currentPackage.license);
        this.setField("PackageType", this.currentPackage.type);
        this.setField("PackageCategory", this.currentPackage.category);
        this.setField("PackageFeed", this.currentPackage.feedString);

		this.buttonManger();
    },
    
    //Shows value in the field, or hides the field's box when the package has
    //none: feeds leave out Homepage, License and others, which showed as
    //"undefined".
    setField: function (name, value) {
        var has = value !== undefined && value !== null && value !== false && value !== "";
        this.$[name].setContent(has ? String(value) : "");
        this.$[name].parent.parent.setShowing(has);
    },

    buttonManger: function() {
    	if ( this.currentPackage.isInstalled === true){
    		this.$.InstallButton.hide();
    		this.$.UpdateButton.hide();
       		this.$.RemoveButton.show();
			this.$.LaunchButton.show();
    	}else{
    		this.$.InstallButton.show();
    		this.$.UpdateButton.hide();
    		//a saved package that is not installed: Remove takes it off the list
    		this.$.RemoveButton.setShowing(!!this.currentPackage.isInSavedList);
			this.$.LaunchButton.hide();
    	}
    	
    	if(this.currentPackage.hasUpdate){
    		this.$.UpdateButton.show();
    	}
    },
    
    humanFileSize: function(bytes, si) {
    	var thresh = si ? 1000 : 1024;
    	bytes = parseFloat(bytes);
    	if (!isFinite(bytes)) return $L("Unknown"); //e.g. installed from an app catalog, not in a feed
    	if(bytes < thresh) return bytes + ' B';
    	var units = si ? ['kB','MB','GB','TB','PB','EB','ZB','YB'] : ['KiB','MiB','GiB','TiB','PiB','EiB','ZiB','YiB'];
    	var u = -1;
    	do {
        	bytes /= thresh;
        	++u;
    	} while(bytes >= thresh);
    	return bytes.toFixed(1)+' '+units[u];
	},
});
