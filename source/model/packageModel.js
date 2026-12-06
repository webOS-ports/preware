/* *** Info ***
 * information on package standard is:
 * http://www.webos-internals.org/wiki/Packaging_Standards
 */
/*jslint sloppy: true, regexp: true */
/*global enyo, preware, IPKGService, isNumeric, $L, console */

String.prototype.include = function (pattern) {
    return this.indexOf(pattern) > -1;
};

// tells you if val is "numeric"
var isNumeric = function (val) {
    if (isNaN(parseFloat(val))) {
        return false;
    }
    return true;
};


enyo.kind({
    name: "preware.PackageModel",
    kind: "enyo.Control",

    // onPackageProgressMessage: { //emitted during install to allow status output.
    //    message: "some status message",
    //    progress: true/false => show progress meter true/false
    //    progValue: [1-100]        => progress value
    //    error: true/false        => true if an error occured.
    //    }
    // onBackendSimpleMessage: { msg: text message } //emitted at the end of operations.
    // onPackageRefresh: {} // emitted at operations that require UI to reload package information.

    //a feed value that should be a list, but may be a single value.
    asList: function (value) {
        return enyo.isArray(value) ? value : [value];
    },
    doSimpleMessage: function (msg) {
        enyo.Signals.send("onBackendSimpleMessage", {message: msg});
    },
    doProgressMessage: function (obj) {
        enyo.Signals.send("onPackageProgressMessage", obj);
    },


    // initialize function which loads all the data from the info object
    constructor: function (info, infoObj) {
        this.inherited(arguments);

        try {
            // load up some default items incase the package has no sourceObj (like installed applications not in any feeds)
            this.pkg =                       (infoObj && infoObj.pkg ? infoObj.pkg : false);
            this.type =                      (infoObj && infoObj.type ? infoObj.type : false);
            this.category =                  false;
            this.version =                   false;
            this.maintainer =                false;
            this.title =                     (infoObj && infoObj.title ? infoObj.title : false);
            this.size =                      false;
            this.filename =                  (infoObj && infoObj.filename ? infoObj.filename : false);
            this.location =                  (infoObj && infoObj.location ? infoObj.location : false);
            this.locationFeed =              false; //the feed location was listed in, see PackagesModel.loadPackage
            this.hasUpdate =                 false;
            this.icon =                      false;
            this.iconImg =                   {object: false, loading: false, loaded: false, target: false, local: false};
            this.date =                      false;
            this.price =                     false;
            this.feeds =                     ['Unknown'];
            this.feedString =                'Unknown';
            this.countries =                 [];
            this.countryString =             false;
            this.languages =                 [];
            this.languageString =            false;
            this.homepage =                  false;
            this.license =                   false;
            this.description =               false;
            this.changelog =                 false;
            this.screenshots =               [];
            this.depends =                   [];
            this.flags =                     {install:    {RestartLuna: false, RestartJava: false, RestartDevice: false},
                                               update:    {RestartLuna: false, RestartJava: false, RestartDevice: false},
                                               remove:    {RestartLuna: false, RestartJava: false, RestartDevice: false}};
            this.isInstalled =               false;
            this.dateInstalled =             false;
            this.sizeInstalled =             false;
            this.appCatalog =                false;
            this.isInSavedList =             false;
            this.minWebOSVersion =           '1.0.0';
            this.maxWebOSVersion =           '99.9.9';
            this.devices =                   [];
            this.deviceString =              false;
            this.preInstallMessage =         false;
            this.preUpdateMessage =          false;
            this.preRemoveMessage =          false;
            this.blacklisted =               false;

            // load the info
            this.infoLoad(info);

            // check up on what we've loaded to make sure stuff thats needed isn't blank
            if (!this.category || this.category === 'misc') {
                this.category = 'Unsorted';
            }
            if (!this.type) {
                this.type = 'Unknown';
            }
        } catch (e) {
            console.error('error in packageModel#create: ' + e);
        }
    },

    infoUpdate: function (newPackage) {
        try {
            // check if its newer
            var newer = preware.PackagesModel.versionNewer(this.version, newPackage.version);

            if (!newPackage.isInstalled && !this.isInstalled && newer) {
                // Package in multiple feeds, with different versions
                //alert('Replace Type: 1');
                // Fill in any missing information from the older version
                newPackage.infoLoadFromPkg(this);
                return newPackage;
            }

            if (newPackage.isInstalled && !this.isInstalled && !newer) {
                // Package in multiple feeds, older version installed from later feed
                // (why wasn't it found in the status file?)
                //alert('Replace Type: 2');
                this.isInstalled = true;
                this.hasUpdate = true; // comment when status is last?
                this.versionInstalled = newPackage.version;
                this.infoLoadFromPkg(newPackage);
                return false;
            }

            if (!newPackage.isInstalled && this.isInstalled && !newer) {
                // Package loaded from status, and same or older version in a feed
                //alert('Replace Type: 3');
                this.isInstalled = true;
                //this.hasUpdate = false; // this fixes the not update thing?
                //this.versionInstalled = newPackage.version; // don't override the newer version
                this.infoLoadFromPkg(newPackage);
                return false;
            }

            if (newPackage.isInstalled && !this.isInstalled && newer) {
                // Package in multiple feeds, installed from later version
                //alert('Replace Type: 4');
                newPackage.isInstalled = true;
                //newPackage.hasUpdate = false; // this fixes the not update thing?
                newPackage.versionInstalled = this.version;
                newPackage.infoLoadFromPkg(this);
                return newPackage;
            }

            if (!newPackage.isInstalled && this.isInstalled && newer) {
                // Package in multiple feeds, installed from earlier version
                //alert('Replace Type: 5');
                newPackage.isInstalled = true;
                newPackage.hasUpdate = true;
                newPackage.versionInstalled = this.version;
                newPackage.infoLoadFromPkg(this);
                return newPackage;
            }

            // Neither package is installed, and the versions are the same.
            //alert('Replace Type: 6');
            // Just use the information from the first package found
            // this.infoLoadFromPkg(newPackage);
            return false;
        } catch (e) {
            console.error('error in packageModel#infoUpdate: ' + e);
        }
    },

    infoLoad: function (info) {
        var splitRes, i, r, match, tmp, sourceJson = {}, blacklist, b, m, lastUpdated;
        try {
            // load data
            this.pkg =      this.pkg      || info.Package;
            this.version =  this.version  || info.Version;
            this.size =     info.size     || info.Size;
            this.filename = this.filename || info.Filename;

            // check if is installed
            if (info.Status && !info.Status.include('not-installed') && !info.Status.include('deinstall')) {
                this.isInstalled = true;
                this.dateInstalled = (info['Installed-Time'] && isNumeric(info['Installed-Time']) ? info['Installed-Time'] : false);
                this.sizeInstalled = info['Installed-Size'];
            }

            // parse package dependencies
            if ((!this.depends || this.depends.length === 0) && info.Depends) {
                //alert(info.Depends);
                splitRes = info.Depends.split(',');
                for (i = 0; i < splitRes.length; i += 1) {
                    //var r = new RegExp(/(.*)\((.*)\)/); // this regex sucks
                    r = /^([^\(]*)[\s]*[\(]?([^0-9]*)[\s]*([0-9.]*)[\)]?/; // this one is win
                    match = splitRes[i].match(r);
                    if (match) {
                        //for(var m = 0; m < match.length; m++) alert(m + ' [' + match[m] + ']');
                        if (match[2]) {
                            match[2] = match[2].trim();
                        } else {
                            match[2] = false;
                        }
                        if (match[3]) {
                            match[3] = match[3].trim();
                        } else {
                            match[3] = false;
                        }

                        this.depends.push({pkg: match[1].trim(), match: match[2], version: match[3]});
                    }
                }
            }

            // check if Source is json object
            // basically, if it has a { in it, we'll assume its json data
            if (info.Source && info.Source.include('{')) {
                // parse json to object
                try {
                    //alert('parsing source '+this.pkg);
                    sourceJson = JSON.parse(info.Source.replace(/\\'/g, "'")); //"
                } catch (e) {
                    console.error('error in packageModel#infoLoad#parse(' + this.pkg + '): ' + info.Source, e);
                    sourceJson = {};
                }

                // check if the object has data we can load or overwrite the defaults with
                if ((!this.type || this.type === 'Unknown') && sourceJson.Type) {
                    this.type = sourceJson.Type;
                }
                // override the type
                if (sourceJson.Type === "AppCatalog") {
                    this.type = "Application";
                    this.appCatalog = true;
                }

                this.category =             this.category            || sourceJson.Category;
                this.title =                this.title               || sourceJson.Title;
                this.icon =                 this.icon                || sourceJson.Icon;
                this.homepage =             this.homepage            || sourceJson.Homepage;
                this.filename =             this.filename            || sourceJson.Filename;
                this.location =             this.location            || sourceJson.Location;
                this.license =              this.license             || sourceJson.License;
                this.description =          this.description         || sourceJson.FullDescription;
                this.changelog =            this.changelog           || sourceJson.Changelog;
                this.preInstallMessage =    this.preInstallMessage   || sourceJson.PreInstallMessage;
                this.preUpdateMessage =     this.preUpdateMessage    || sourceJson.PreUpdateMessage;
                this.preRemoveMessage =     this.preRemoveMessage    || sourceJson.PreRemoveMessage;
                // the feeds call it LastUpdated (and so does infoSave below)
                lastUpdated = sourceJson.LastUpdated !== undefined ? sourceJson.LastUpdated : sourceJson.LastUpdate;
                this.date =                 this.date                || (isNumeric(lastUpdated) ? lastUpdated : undefined);
                if ((!this.screenshots || this.screenshots.length === 0) && sourceJson.Screenshots) {
                    this.screenshots = sourceJson.Screenshots;
                }

                if (!this.price && sourceJson.Price) {
                    this.price = sourceJson.Price;
                    preware.PackagesModel.hasPrices = true;
                }

                if (sourceJson.MinWebOSVersion) {
                    this.minWebOSVersion = sourceJson.MinWebOSVersion;
                }
                if (sourceJson.MaxWebOSVersion) {
                    this.maxWebOSVersion = sourceJson.MaxWebOSVersion;
                }

                // some feeds (the App Museum) give a single value instead of a list
                if (sourceJson.DeviceCompatibility) {
                    this.devices = this.asList(sourceJson.DeviceCompatibility);
                    this.deviceString = this.devices.join(", ");
                }

                if (sourceJson.Feed) {
                    this.feeds = [sourceJson.Feed];
                    this.feedString = sourceJson.Feed;
                }

                if (sourceJson.Countries) {
                    this.countries = this.asList(sourceJson.Countries);
                    this.countryString = this.countries.join(", ");
                }

                if (sourceJson.Languages) {
                    this.languages = this.asList(sourceJson.Languages);
                    this.languageString = this.languages.join(", ");
                }

                if (sourceJson.PostInstallFlags) {
                    this.flags.install.RestartLuna        = sourceJson.PostInstallFlags.include('RestartLuna');
                    this.flags.install.RestartJava        = sourceJson.PostInstallFlags.include('RestartJava');
                    this.flags.install.RestartDevice      = sourceJson.PostInstallFlags.include('RestartDevice');
                }
                if (sourceJson.PostUpdateFlags) {
                    this.flags.update.RestartLuna        = sourceJson.PostUpdateFlags.include('RestartLuna');
                    this.flags.update.RestartJava        = sourceJson.PostUpdateFlags.include('RestartJava');
                    this.flags.update.RestartDevice      = sourceJson.PostUpdateFlags.include('RestartDevice');
                }
                if (sourceJson.PostRemoveFlags) {
                    this.flags.remove.RestartLuna        = sourceJson.PostRemoveFlags.include('RestartLuna');
                    this.flags.remove.RestartJava        = sourceJson.PostRemoveFlags.include('RestartJava');
                    this.flags.remove.RestartDevice      = sourceJson.PostRemoveFlags.include('RestartDevice');
                }
            }

            // load info that may not be in source object
            if (!this.category &&    info.Section) {
                this.category = info.Section;
            }
            if (!this.title && info.Description) {
                this.title = info.Description;
            }

            // parse maintainer
            if ((!this.maintainer || this.maintainer.length === 0) && info.Maintainer) {
                this.maintainer = [];
                splitRes = info.Maintainer.split(',');
                r = new RegExp("^([^<]*)<([^>]*)>?"); // this one is win
                for (i = 0; i < splitRes.length; i += 1) {
                    match = splitRes[i].trim().match(r);
                    if (match) {
                        tmp = {name: match[1].trim(), url: match[2]};
                        if (tmp.url.include('@')) {
                            // remove stupid default palm address for palm-package'd apps
                            if (tmp.url === 'palm@palm.com' ||        // v1.1 style
                                    tmp.url === 'nobody@example.com') {// v1.2 style
                                tmp.url = false;
                            } /*else {
                                tmp.url = 'mailto:' + tmp.url + '?subject=' + this.title;
                            }*/
                        }
                        this.maintainer.push(tmp);
                    } else {
                        this.maintainer.push({name: splitRes[i].trim(), url: false});
                    }
                }
            }

            // check blacklist
            blacklist = preware.PrefCookie.get().blackList;
            if (!this.blacklisted && blacklist && blacklist.length > 0 && !this.isInstalled && !this.isInSavedList) {
                for (b = 0; b < blacklist.length; b += 1) {
                    if (!this.blacklisted) {
                        if (blacklist[b].field === 'title' && this.title && this.title.toLowerCase().include(blacklist[b].search.toLowerCase())) {
                            this.blacklisted = true;
                        } else if (blacklist[b].field === 'maintainer' && this.maintainer.length > 0) {
                            for (m = 0; m < this.maintainer.length; m += 1) {
                                if (this.maintainer[m].name.toLowerCase().include(blacklist[b].search.toLowerCase())) {
                                    this.blacklisted = true;
                                }
                            }
                        } else if (blacklist[b].field === 'id' && this.pkg.toLowerCase().include(blacklist[b].search.toLowerCase())) {
                            this.blacklisted = true;
                        } else if (blacklist[b].field === 'desc' && this.description && this.description.toLowerCase().include(blacklist[b].search.toLowerCase())) {
                            this.blacklisted = true;
                        } else if (blacklist[b].field === 'category' && this.category && this.category.toLowerCase().include(blacklist[b].search.toLowerCase())) {
                            this.blacklisted = true;
                        }
                    }
                }
            }

        } catch (error) {
            console.error('error in packageModel#infoLoad: ' + error);
        }
    },

    infoLoadFromPkg: function (pkg) {
        try {
            if ((!this.type || this.type === 'Unknown') && pkg.type) {
                this.type = pkg.type;
            }
            // override the type
            if (this.appCatalog || (this.type === "AppCatalog") ||
                            pkg.appCatalog || (pkg.type === "AppCatalog")) {
                this.type = "Application";
                this.appCatalog = true;
            } else {
                this.appCatalog = false;
            }

            // check blacklist
            if (pkg.blacklisted === true) {
                this.blacklisted = true;
            }

            if (!this.title || this.title === 'This is a webOS application.') {
                this.title = pkg.title;
            }
            if (this.category === 'Unsorted') {
                this.category =    pkg.category;
            }
            // only take the other one's maintainers if it has any (a feed entry
            // may have none: false)
            if ((!this.maintainer || this.maintainer.length === 0 ||
                    (this.maintainer.length === 1 && this.maintainer[0].name === 'N/A')) &&
                    enyo.isArray(pkg.maintainer) && pkg.maintainer.length > 0) {
                this.maintainer = pkg.maintainer;
            }
            this.date = this.date || (isNumeric(pkg.date) ? pkg.date : undefined);
            this.dateInstalled = this.dateInstalled || (isNumeric(pkg.dateInstalled) ? pkg.dateInstalled : undefined);

            this.maintUrl             =     this.maintUrl             || pkg.maintUrl;
            this.size                 =     this.size                 || pkg.size;
            this.filename             =     this.filename             || pkg.filename;
            if (!this.location) { //the location and the feed it is from go together
                this.location = pkg.location;
                this.locationFeed = pkg.locationFeed;
            }
            this.price                =     this.price                || pkg.price;
            this.homepage             =     this.homepage             || pkg.homepage;
            this.license              =     this.license              || pkg.license;
            this.description          =     this.description          || pkg.description;
            this.changelog            =     this.changelog            || pkg.changelog;
            this.isInstalled          =     this.isInstalled          || pkg.isInstalled;
            this.hasUpdate            =     this.hasUpdate            || pkg.hasUpdate;
            this.sizeInstalled        =     this.sizeInstalled        || pkg.sizeInstalled;
            this.isInSavedList        =     this.isInSavedList        || pkg.isInSavedList;
            this.preInstallMessage    =     this.preInstallMessage    || pkg.preInstallMessage;
            this.preUpdateMessage     =     this.preUpdateMesssage    || pkg.preUpdateMessage;
            this.preRemoveMessage     =     this.preRemoveMessage     || pkg.preRemoveMessage;

            if (!this.icon) {
                this.icon = pkg.icon;
                this.iconImg.local = false;
            }

            // join feeds
            if (this.feeds[0] === 'Unknown') {
                this.feeds = pkg.feeds;
                this.feedString = pkg.feedString;
            }

            // join devices
            if (this.devices.length === 0) {
                this.devices = pkg.devices;
                this.deviceString = pkg.deviceString;
            }

            // join countries
            if (this.countries.length === 0) {
                this.countries = pkg.countries;
                this.countryString = pkg.countryString;
            }

            // join languages
            if (this.languages.length === 0) {
                this.languages = pkg.languages;
                this.languageString = pkg.languageString;
            }

            // join deps
            if (this.depends.length === 0 && pkg.depends.length > 0) {
                this.depends = pkg.depends;
            }

            // join screenshots
            if (this.screenshots.length === 0 && pkg.screenshots.length > 0) {
                this.screenshots = pkg.screenshots;
            }

            // join flags
            this.flags.install.RestartLuna        = this.flags.install.RestartLuna      || pkg.flags.install.RestartLuna;
            this.flags.install.RestartJava        = this.flags.install.RestartJava      || pkg.flags.install.RestartJava;
            this.flags.install.RestartDevice      = this.flags.install.RestartDevice    || pkg.flags.install.RestartDevice;
            this.flags.update.RestartLuna         = this.flags.update.RestartLuna       || pkg.flags.update.RestartLuna;
            this.flags.update.RestartJava         = this.flags.update.RestartJava       || pkg.flags.update.RestartJava;
            this.flags.update.RestartDevice       = this.flags.update.RestartDevice     || pkg.flags.update.RestartDevice;
            this.flags.remove.RestartLuna         = this.flags.remove.RestartLuna       || pkg.flags.remove.RestartLuna;
            this.flags.remove.RestartJava         = this.flags.remove.RestartJava       || pkg.flags.remove.RestartJava;
            this.flags.remove.RestartDevice       = this.flags.remove.RestartDevice     || pkg.flags.remove.RestartDevice;
        } catch (e) {
            console.error('error in packageModel#infoLoadFromPkg (' + this.pkg + '): ' + e);
        }
    },

    infoSave: function () {
        var info = {}, fields = [];

        try {
            // load data
            info.Package = this.pkg;
            //alert('info.Package: ' + info.Package);
            if (this.version) {
                info.Version = this.version;
            }
            //alert('info.Version: ' + info.Version);
            if (this.size) {
                info.Size = this.size;
            }
            //alert('info.Size: ' + info.Size);
            if (this.filename) {
                info.Filename = this.filename;
            }
            //alert('info.Filename: ' + info.Filename);
            if (this.title) {
                info.Description = this.title;
            }
            //alert('info.Description: ' + info.Description);

            // %%% Missing information below: %%%
            // this.screenshots = sourceJson.Screenshots;
            // this.devices = sourceJson.DeviceCompatibility;
            // this.deviceString = sourceJson.DeviceCompatibility.join(",");
            // this.countries = sourceJson.Countries;
            // this.countryString = sourceJson.Countries.join(",");
            // this.languages = sourceJson.Languages;
            // this.languageString = sourceJson.Languages.join(",");
            // this.maintainer = info.Maintainer.split(',');

            if (this.appCatalog) {
                fields.push('"Type": "AppCatalog"');
            } else {
                fields.push('"Type": "' + this.type + '"');
            }
            if (this.category) {
                fields.push('"Category": "' + this.category + '"');
            }
            if (this.title) {
                fields.push('"Title": "' + this.title + '"');
            }
            if (this.icon) {
                fields.push('"Icon": "' + this.icon + '"');
            }
            if (this.date) {
                fields.push('"LastUpdated": "' + this.date + '"');
            }
            if (this.homepage) {
                fields.push('"Homepage": "' + this.homepage + '"');
            }
            if (this.license) {
                fields.push('"License": "' + this.license + '"');
            }
            if (this.description) {
                fields.push('"FullDescription": "' + this.description + '"');
            }
            if (this.changelog) {
                fields.push('"Changelog": "' + this.changelog + '"');
            }
            info.Source = '{ ' + fields.join(", ") + ' }';
            //alert('info.Source: ' + info.Source);

        } catch (e) {
            console.error('error in packageModel#infoSave: ' + e);
        }

        return info;
    },

    loadAppinfoFile: function (callback) {
        preware.IPKGService.getAppinfoFile(this.loadAppinfoFileResponse.bind(this, callback), this.pkg);
    },

    loadAppinfoFileResponse: function (callback, payload) {
        if (payload.returnValue === false) {
            // hit control file
            this.loadControlFile(callback);
            return;
        }

        if (payload.stage === 'start') {
            // at start we clear the old data to make sure its empty
            this.rawData = '';
        } else if (payload.stage === 'middle') {
            // in the middle, we append the data
            if (payload.contents) {
                this.rawData += payload.contents;
            }
        } else if (payload.stage === 'end') {
            // at end, we parse the data we've received this whole time
            if (this.rawData !== '') {
                var appInfo = {};
                try {
                    //alert("parsing appinfo "+this.pkg);
                    appInfo = JSON.parse(this.rawData);
                } catch (e1) {
                    //alert("error in appinfo "+this.pkg);
                    console.error('error in packageModel#loadAppinfoFileResponse#parse' + this.rawData, e1);
                }

                if ((!this.type || this.type === '' || this.type === 'Unknown') && this.title === 'This is a webOS application.') {
                    // assume application if its unknown and has an appinfo
                    this.type = 'Application';
                }
                if ((!this.title || this.title === '' || this.title === 'This is a webOS application.') && appInfo.title) {
                    this.title = appInfo.title;
                }
                if (!this.icon || this.icon === '') {
                    this.iconImg.local = true;
                    if (appInfo.icon) {
                        this.icon = '/media/cryptofs/apps/usr/palm/applications/' + this.pkg + '/' + appInfo.icon;
                    } else {
                        this.icon = '/media/cryptofs/apps/usr/palm/applications/' + this.pkg + '/icon.png';
                    }
                }
                if ((!this.maintainer || this.maintainer.length === 0 ||
                     (this.maintainer.length === 1 && this.maintainer[0].name === 'N/A')) &&
                    (appInfo.vendor || appInfo.vendorurl)) {
                    this.maintainer = [{name: appInfo.vendor || 'N/A', url: appInfo.vendorurl || false}];
                }
            }

            // hit control file
            this.loadControlFile(callback);
        }
    },

    loadControlFile: function (callback) {
        preware.IPKGService.getControlFile(this.loadControlFileResponse.bind(this, callback), this.pkg);
    },
    loadControlFileResponse: function (callback, payload) {
        if (payload.returnValue === false) {
            if (callback) {
                callback();
            }
            return;
        }

        var data, lineRegExp, info, match, x;
        if (payload.stage === 'start') {
            // at start we clear the old data to make sure its empty
            this.rawData = '';
        } else if (payload.stage === 'middle') {
            // in the middle, we append the data
            if (payload.contents) {
                this.rawData += payload.contents;
            }
        } else if (payload.stage === 'end') {
            // at end, we parse the data we've received this whole time
            if (this.rawData !== '') {
                data = this.rawData.split(/\n/);
                lineRegExp = new RegExp(/[\s]*([^:]*):[\s]*(.*)[\s]*$/);
                info = {    // blank information
                    Architecture: '',
                    Section: '',
                    Package: '',
                    Depends: '',
                    Maintainer: '',
                    Version: '',
                    Description: '',
                    Source: ''
                };

                for (x = 0; x < data.length; x += 1) {
                    match = lineRegExp.exec(data[x]);
                    if (match) {
                        if (match[1] && match[2]) {
                            info[match[1]] = match[2];
                        }
                    }
                }

                try {
                    //alert("parsing control "+this.pkg);
                    this.infoLoad(info);
                } catch (e) {
                    //alert("error in control "+this.pkg);
                    console.error('error in packageModel#loadControlFileResponse#infoLoad' + this.rawData, e);
                }
            }

            if (callback) {
                callback();
            }
        }
    },

    // checks if this package is in the feed
    inFeed: function (feed) {
        var f;
        for (f = 0; f < this.feeds.length; f += 1) {
            if (this.feeds[f] === feed) {
                return true;
            }
        }
        return false;
    },

    // checks if this package is in the country
    inCountry: function (country) {
        var f;
        for (f = 0; f < this.countries.length; f += 1) {
            if (this.countries[f] === country) {
                return true;
            }
        }
        return false;
    },

    // checks if this package is in the language
    inLanguage: function (language) {
        var f;
        for (f = 0; f < this.languages.length; f += 1) {
            if (this.languages[f] === language) {
                return true;
            }
        }
        return false;
    },

    getDependencies: function (justNeeded) {
        var returnArray = [], d, p;

        if (this.depends.length > 0) {
            for (d = 0; d < this.depends.length; d += 1) {

                if (preware.PackagesModel.packages.length > 0) {
                    for (p = 0; p < preware.PackagesModel.packages.length; p += 1) {
                        // From any feed, the legacy webOS ones included: most of their
                        // packages are JS apps and services that work on LuneOS.
                        if (preware.PackagesModel.packages[p].pkg === this.depends[d].pkg) {
                            //alert(preware.PackagesModel.packages[p].title);
                            //for (var t in this.depends[d]) alert(t + ': ' + this.depends[d][t]);

                            if (!justNeeded) {
                                returnArray.push(p);
                            } else { // if we want just whats needed, check for updates
                                if (preware.PackagesModel.packages[p].isInstalled) {
                                    // if it has an update, it's a dependency
                                    if (preware.PackagesModel.packages[p].hasUpdate) {
                                        returnArray.push(p);
                                    }
                                } else { // if its not installed then we'll assume we need
                                    returnArray.push(p);
                                }
                            }
                        }
                    }
                }
            }
        }
        return returnArray;
    },

    getDependenciesRecursive: function (justNeeded) {
        // setup our return array
        var deps = [],
            // get all recursive dependencies
            rawDeps = this.getDependenciesRecursiveFunction(justNeeded, 0),
            n,
            r,
            pushIt; //loop variables

        if (rawDeps.length > 0) {
            // sort them by depth
            rawDeps.sort(function (a, b) {
                return b.d - a.d;
            });

            // remove dups while adding to the final list
            for (n = 0; n < rawDeps.length; n += 1) {
                pushIt = true;
                if (deps.length > 0) {
                    for (r = 0; r < deps.length; r += 1) {
                        if (rawDeps[n].id === deps[r]) {
                            pushIt = false;
                        }
                    }
                }
                if (pushIt) {
                    deps.push(rawDeps[n].id);
                }
            }
        }
        return deps;
    },

    //seen: the packages on the way here, so that packages depending on each
    //other don't loop forever.
    getDependenciesRecursiveFunction: function (justNeeded, depth, seen) {
        if (!depth && depth !== 0) {
            depth = 0;
        }
        var returnArray = [],
            depTest = this.getDependencies(justNeeded),
            p,
            r,
            recTest;

        seen = (seen || []).concat([this.pkg]);
        if (depTest.length > 0) {
            for (p = 0; p < depTest.length; p += 1) {
                if (seen.indexOf(preware.PackagesModel.packages[depTest[p]].pkg) !== -1) {
                    continue;
                }
                returnArray.push({d: depth, id: depTest[p]});

                recTest = preware.PackagesModel.packages[depTest[p]].getDependenciesRecursiveFunction(justNeeded, depth + 1, seen);
                if (recTest.length > 0) {
                    for (r = 0; r < recTest.length; r += 1) {
                        returnArray.push({d: recTest[r].d, id: recTest[r].id});
                    }
                }
            }
        }
        return returnArray;
    },

    getDependent: function (justInstalled, installedFirst) {
        var packageArray = [],
            returnArray = [],
            p,
            d;

        for (p = 0; p < preware.PackagesModel.packages.length; p += 1) {
            // this is for real
            for (d = 0; d < preware.PackagesModel.packages[p].depends.length; d += 1) {
                if (preware.PackagesModel.packages[p].depends[d].pkg === this.pkg) {
                    //alert(preware.PackagesModel.packages[p].title);

                    if (!justInstalled) {
                        packageArray.push(p);
                    } else {
                        if (preware.PackagesModel.packages[p].isInstalled) {
                            packageArray.push(p);
                        }
                    }
                }
            }
        }

        if (packageArray.length > 0 && installedFirst) {
            for (p = 0; p < packageArray.length; p += 1) {
                if (preware.PackagesModel.packages[packageArray[p]].isInstalled) {
                    returnArray.push(packageArray[p]);
                }
            }
            for (p = 0; p < packageArray.length; p += 1) {
                if (!preware.PackagesModel.packages[packageArray[p]].isInstalled) {
                    returnArray.push(packageArray[p]);
                }
            }
        } else {
            returnArray = packageArray;
        }
        return returnArray;
    },

    matchItem: function (item) {
        var matchIt = false;

        // check blacklist
        if (this.blacklisted) {
            return false;
        }

        // push packages that meet the listing
        if ((item.pkgList === 'all') ||
                (item.pkgList === 'other' &&
                 this.type !== 'Application' &&
                 this.type !== 'Theme' &&
                 this.type !== 'Patch')) {
            matchIt = true;
            // if is installed and installed is not to be shown, dont push it
            if (this.isInstalled && !preware.PrefCookie.get().listInstalled) {
                matchIt = false;
                // if it is installed and is not to be shown but its the "list of everything", push it anyways
                if (item.pkgType === 'all' && item.pkgFeed === 'all' && item.pkgCat === 'all') {
                    matchIt = true;
                }
            }
            // if it is not installed, but is in the saved list and not in a feed, then dont push it
            if (!this.isInstalled && this.isInSavedList && (this.feeds[0] === 'Unknown')) {
                matchIt = false;
            }
        } else if (item.pkgList === 'updates' && this.hasUpdate) {
            matchIt = true;
        } else if (item.pkgList === 'installed' && this.isInstalled) {
            matchIt = true;
        } else if (item.pkgList === 'saved' && this.isInSavedList &&
                   (!this.appCatalog || preware.PrefCookie.get().useTuckerbox)) {
            matchIt = true;
        }

        // check type and dont push if not right
        if (item.pkgType !== 'all' && item.pkgType !== '' && item.pkgType !== this.type) {
            matchIt = false;
        }

        // check feed and dont push if not right
        if (item.pkgFeed !== 'all' && item.pkgFeed !== '' && !this.inFeed(item.pkgFeed)) {
            matchIt = false;
        }

        // check category and dont push if not right
        if (item.pkgCat !== 'all' && item.pkgCat !== '' && item.pkgCat !== this.category) {
            matchIt = false;
        }

        // return if it matches!
        return matchIt;
    },

    /* ------- below are for package actions -------- */
    launch: function () {
        if (this.isInstalled && this.type === 'Application') {
            var request = new enyo.ServiceRequest({
                service: "palm://com.palm.applicationManager/",
                method: "launch"
            });
            //request.response(this, this.handleGetPreferencesResponse);
            return request.go({id: this.pkg});
        }
    },
    doRedirect: function () {
        var request = new enyo.ServiceRequest({
            service: "palm://com.palm.applicationManager",
            method: "open"
        });
        return request.go({
            target: "http://developer.palm.com/appredirect/?packageid=" + this.pkg
        });
    },

    //multi is piped through from packagesModel.doMultiInstall.
    doInstall: function (skipDeps, multi) {
        try {
            // check dependencies and do multi-install
            if (!skipDeps) {
                this.doProgressMessage({message: $L("Checking Dependencies")});
                var deps = this.getDependenciesRecursive(true); // true to get "just needed" packages
                if (deps.length > 0) {
                    preware.PackagesModel.checkMultiInstall(this, deps);
                    return;
                }
            }

            // start action
            this.doProgressMessage({message: $L("Downloading / Installing<br />") + this.title});

            preware.IPKGService.logClear();
            // call install service
            preware.IPKGService.install(this.onInstall.bind(this, multi), this.pkg, this.filename, this.location.replace(/ /g, "%20"), this.confirmed);
        } catch (e) {
            console.error('error in packageModel#doInstall: ' + e);
        }
    },
    doUpdate: function (skipDeps, multi) {
        try {
            // check dependencies and do multi-install
            if (!skipDeps) {
                this.doProgressMessage({message: $L("Checking Dependencies")});
                var deps = this.getDependenciesRecursive(true); // true to get "just needed" packages
                if (deps.length > 0) {
                    preware.PackagesModel.checkMultiInstall(this, deps);
                    return;
                }
            }

            // start action
            this.doProgressMessage({message: $L("Downloading / Updating") + this.title});

            preware.IPKGService.logClear();
            if (preware.typeConditions.can(this.type, 'updateAsReplace')) {
                preware.IPKGService.replace(this.onUpdate.bind(this, multi), this.pkg, this.filename, this.location.replace(/ /g, "%20"), this.confirmed);
                this.doProgressMessage({message: 'Downloading / Replacing<br />' + this.title});
            } else {
                preware.IPKGService.install(this.onUpdate.bind(this, multi), this.pkg, this.filename, this.location.replace(/ /g, "%20"), this.confirmed);
            }
        } catch (e) {
            console.error('error in packageModel#doUpdate: ' + e);
        }
    },
    doRemove: function (skipDeps) {
        try {
            // check dependencies and do multi-install
            if (!skipDeps) {
                this.doProgressMessage({message: $L("Checking Dependencies")});
                var deps = this.getDependent(true); // true to get "just installed" packages
                if (deps.length > 0) {
                    preware.PackagesModel.checkMultiRemove(this, deps);
                    return;
                }
            }

            // start action
            this.doProgressMessage({message: $L("Removing")});

            preware.IPKGService.logClear();
            // call remove service
            preware.IPKGService.remove(this.onRemove.bind(this), this.pkg);
        } catch (e) {
            console.error('error in packageModel#doRemove: ' + e);
        }
    },

    //removes this package from the Saved Package List (the snapshot taken the
    //first time packages loaded). There is no way to add to it afterwards, to
    //match the original Preware.
    unsave: function () {
        var saved = preware.PrefCookie.get().savedPackages.slice(), index = saved.indexOf(this.pkg);
        if (index !== -1) {
            saved.splice(index, 1);
            preware.PrefCookie.put("savedPackages", saved);
        }
        this.isInSavedList = false;
        enyo.Signals.send("onPackageRefresh");
    },

    //the service refused to go on without the user's OK: show what the package
    //does, then install again with confirmed: true, or give up.
    askConfirm: function (payload, multi, kind) {
        var items = [], scripts = payload.scripts || [], msg;
        if (scripts.length) {
            items.push($L("It runs scripts as root while it is installed and removed") + " (" +
                enyo.dom.escape(scripts.join(", ")) + "). " +
                // org.webosports.service.ipkg runs them confined; legacy webOS's service does not
                (preware.Platform.isLegacy ?
                        $L("They can change anything on your device.") :
                        $L("They can change your apps, settings and files, but not the system itself; a package whose scripts need that is not installed.")));
        }
        if (payload.outsideFiles) {
            items.push($L("It puts files outside its own folder") +
                (payload.example ? " (" + $L("for example") + " " + enyo.dom.escape(payload.example) + ")" : "") + ".");
        }
        if (payload.linksOut) {
            items.push($L("It has links that point outside its own folder."));
        }
        if (payload.trailingData) {
            items.push($L("Its archive has extra data after its end, which is not installed."));
        }
        if (payload.insecureDownload) {
            items.push($L("It was downloaded over plain http from outside your feeds, so it may have been changed on the way."));
        }
        // Plain paragraphs, as in Preware's other dialogs (e.g. Third-party Feed).
        msg = "<p>" + enyo.dom.escape(this.title || this.pkg) + " " +
            $L("needs your OK before it is installed.") + "</p><p>" +
            items.join("</p><p>") + "</p><p>" +
            $L("Only install it if you trust where it comes from.") + "</p>";
        this.doProgressMessage({message: $L("Waiting for your OK")});
        enyo.Signals.send("onPackageConfirmRequired", {
            message: msg,
            callback: this.confirmAnswered.bind(this, multi, kind, payload.confirmToken)
        });
    },
    //token: the confirm reply's confirmToken. The service installs only the
    //package it was computed from; if a new download differs, it asks again.
    confirmAnswered: function (multi, kind, token, value) {
        var msg;
        if (value === "ok") {
            this.confirmed = token || true;
            try {
                if (kind === "update") {
                    this.doUpdate(true, multi);
                } else {
                    this.doInstall(true, multi);
                }
            } finally {
                this.confirmed = false;
            }
            return;
        }
        msg = kind === "update" ? $L("Update cancelled") : $L("Installation cancelled");
        if (multi !== undefined) {
            preware.PackagesModel.multiStepDone(multi, msg);
            return;
        }
        this.doSimpleMessage(msg);
    },
    onInstall: function (multi, payload) {
        var msg, msgError;

        try {
            // log payload for display
            preware.IPKGService.logPayload(preware.IPKGService.markFailure(payload));

            // the service wants the user's OK first (scripts, files outside the app)
            if (payload && payload.stage === "confirm") {
                this.askConfirm(payload, multi, "install");
                return;
            }

            if (!payload) {
                msg = $L("Error Installing: Communication Error");
                msgError = true;
            } else {
                if (!payload.returnValue) {
                    msg = $L("Error Installing: No Further Information");
                    msgError = true;
                }
                if (payload.stage === "failed") {
                    msg = $L("Error Installing: ") + preware.IPKGService.getLastError();
                    msgError = true;
                } else if (payload.stage === "status") {
                    this.doProgressMessage({message: $L("Downloading / Installing<br />") + payload.status});
                    return;
                } else if (payload.stage === "completed") {
                    // update info
                    this.isInstalled = true;

                    // message
                    msg = this.type + $L(" installed");
                    enyo.Signals.send("onPackageRefresh");

                    // do finishing stuff
                    if (multi !== undefined) {
                        preware.PackagesModel.multiStepDone(multi);
                        return;
                    } else {
                        if (this.hasFlags('install')) {
                            this.requestAction(msg, 'install');
                            return;
                        } else {
                            // we run this anyways to get the rescan
                            this.runFlags('install');
                        }
                    }
                } else if (preware.IPKGService.isNotRunning(payload)) {
                    // we keep this around for services without flags that have a javarestart in their scripts
                    // of course, it might get here on accident, but thats a risk we'll have to take for now [2]

                    // update info
                    this.isInstalled = true;

                    // message
                    msg = this.type + $L(" installed");
                    msgError = true;
                    enyo.Signals.send("onPackageRefresh");

                    if (multi !== undefined) {
                        preware.PackagesModel.multiStepDone(multi);
                        return;
                    }
                } else {
                    return;
                }
            }

            if (multi !== undefined) {
                preware.PackagesModel.multiStepDone(multi, msg);
                return;
            }
            if (msgError) {
                console.error("assistant.actionMessage not yet replaced, logging instead");
                enyo.log(
                    msg
                    //[{label:$L("Ok"), value:'ok'}, {label:$L("IPKG Log"), value:'view-log'}]
                );
                this.doSimpleMessage(msg);
            } else {
                this.doSimpleMessage(msg);
            }
        } catch (e) {
            console.error('error in packageModel#onInstall: ' + e);
        }
    },
    onUpdate: function (multi, payload) {
        var msg, msgError;
        try {
            // log payload for display
            preware.IPKGService.logPayload(preware.IPKGService.markFailure(payload));

            // the service wants the user's OK first (scripts, files outside the app)
            if (payload && payload.stage === "confirm") {
                this.askConfirm(payload, multi, "update");
                return;
            }

            if (!payload) {
                msg = $L("Error Updating: Communication Error");
                msgError = true;
            } else {
                if (!payload.returnValue) {
                    msg = $L("Error Updating: No Further Information");
                    msgError = true;
                }
                if (payload.stage === "failed") {
                    msg = $L("Error Updating: ") + preware.IPKGService.getLastError();
                    msgError = true;
                } else if (payload.stage === "status") {
                    this.doProgressMessage({message: $L("Downloading / Updating<br />") + payload.status});
                    return;
                } else if (payload.stage === "completed") {
                    // update info
                    this.hasUpdate = false;

                    // message
                    msg = this.type + $L(" updated");

                    enyo.Signals.send("onPackageRefresh");

                    // do finishing stuff
                    if (multi !== undefined) {
                        preware.PackagesModel.multiStepDone(multi);
                        return;
                    } else {
                        if (this.hasFlags('update')) {
                            this.requestAction(msg, 'update');
                            return;
                        } else {
                            // we run this anyways to get the rescan
                            this.runFlags('update');
                        }
                    }
                } else if (preware.IPKGService.isNotRunning(payload)) {
                    // we keep this around for services without flags that have a javarestart in their scripts
                    // of course, it might get here on accident, but thats a risk we'll have to take for now


                    // update info
                    this.hasUpdate = false;

                    // message
                    msg = this.type + $L(" updated");
                    msgError = true;
                    enyo.Signals.send("onPackageRefresh");

                    if (multi !== undefined) {
                        preware.PackagesModel.multiStepDone(multi);
                        return;
                    }
                } else {
                    return;
                }
            }

            if (multi !== undefined) {
                preware.PackagesModel.multiStepDone(multi, msg);
                return;
            }
            if (msgError) {
                console.error("assistant.actionMessage not yet replaced, logging instead");
                enyo.log(
                    msg
                    //[{label:$L("Ok"), value:'ok'}, {label:$L("IPKG Log"), value:'view-log'}],
                    //this.errorLogFunction.bindAsEventListener(this)
                );
                this.doSimpleMessage(msg);
            } else {
                this.doSimpleMessage(msg);
            }
        } catch (e) {
            console.error('error in packageModel#onUpdate: ' + e);
        }
    },
    onRemove: function (payload) {
        var msg, msgError;
        try {
            // log payload for display
            preware.IPKGService.logPayload(preware.IPKGService.markFailure(payload));

            if (!payload) {
                msg = $L("Error Removing: Communication Error");
                msgError = true;
            } else {
                if (!payload.returnValue) {
                    msg = $L("Error Removing: ") + preware.IPKGService.getLastError();
                    msgError = true;
                }
                if (payload.stage === "failed") {
                    msg = $L("Error Removing: ") + preware.IPKGService.getLastError();
                    msgError = true;
                } else if (payload.stage === "status") {
                    console.error("assistant.displayAction not yet replaced, logging instead");
                    enyo.log($L("Removing<br />") + payload.status);
                    return;
                } else if (payload.stage === "completed") {
                    // update info
                    this.hasUpdate = false;
                    this.isInstalled = false;

                    enyo.Signals.send("onPackageRefresh");

                    // message
                    msg = this.title + $L(" removed");

                    // do finishing stuff
                    if (this.hasFlags('remove')) {
                        this.requestAction(msg, 'remove');
                        return;
                    } else {
                        // we run this anyways to get the rescan
                        this.runFlags('remove');
                    }
                } else if (preware.IPKGService.isNotRunning(payload)) {
                    // we keep this around for services without flags that have a javarestart in their scripts
                    // of course, it might get here on accident, but thats a risk we'll have to take for now

                    // update info
                    //this.hasUpdate = false;
                    //this.isInstalled = false;

                    // message
                    msg = this.type + $L(" removal probably failed");
                    msgError = true;
                } else {
                    return;
                }
            }

            if (msgError) {
                console.error("assistant.actionMessage not yet replaced, logging instead");
                enyo.log(
                    msg,
                    msgError
                    //[{label:$L("Ok"), value:'ok'}, {label:$L("IPKG Log"), value:'view-log'}],
                    //this.actionFunction.bind(this, 'remove')
                );
            }
            this.doSimpleMessage(msg);
        } catch (e) {
            console.error(e, 'packageModel#onRemove');
        }
    },

    hasFlags: function (type) {
        if (this.flags[type].RestartLuna || this.flags[type].RestartJava || this.flags[type].RestartDevice) {
            return true;
        }
        return false;
    },
    //tell the user a restart is needed and let them decide when to do it.
    requestAction: function (msg, type) {
        this.doSimpleMessage(msg);
        enyo.Signals.send("onPackageActionRequired", {
            message: msg + ':<br /><br />' + this.actionMessage(type),
            callback: this.actionFunction.bind(this, type)
        });
    },
    runFlags: function (type) {
        try {
            if ((this.flags[type].RestartJava && this.flags[type].RestartLuna) || this.flags[type].RestartDevice) {
                preware.IPKGService.restartDevice(function () {});
            }
            if (this.flags[type].RestartJava) {
                preware.IPKGService.restartJava(function () {});
            }
            if (this.flags[type].RestartLuna) {
                preware.IPKGService.restartLuna(function () {});
            }
            // this is always ran...
            if (!preware.PrefCookie.get().avoidBugs && type !== 'remove') {
                preware.IPKGService.rescan(function () {});
            }
        } catch (e) {
            console.error(e, 'packageModel#runFlags');
        }
    },
    errorLogFunction: function (value) {
        if (value === 'view-log') {
            enyo.log("pushScene not yet replaced, open IPKG Log here");
            //this.assistant.controller.stageController.pushScene({name: 'ipkg-log', disableSceneScroller: true});
        }
        return;
    },
    actionFunction: function (type, value) {
        if (value === 'ok') {
            this.runFlags(type);
        } else {
            // we should still rescan...
            if (!preware.PrefCookie.get().avoidBugs && type !== 'remove') {
                preware.IPKGService.rescan(function () {});
            }
        }
        return;
    },
    actionMessage: function (type) {
        var msg = '';
        if (this.flags[type].RestartJava) {
            msg += $L("<b>Java Restart Is Required</b><br /><i>Once you press Ok your device will lose network connection and be unresponsive until it is done restarting.</i><br />");
        }
        if (this.flags[type].RestartLuna) {
            msg += $L("<b>Luna Restart Is Required</b><br /><i>Once you press Ok all your open applications will be closed while luna restarts.</i><br />");
        }
        if ((this.flags[type].RestartJava && this.flags[type].RestartLuna) || this.flags[type].RestartDevice) {
            msg = $L("<b>Device Restart Is Required</b><br /><i>You will need to restart your device to be able to use the package that you just installed.</i><br />");
        }
        return msg;
    }
});
