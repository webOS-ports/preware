enyo.kind({
	name: "Preware.ChoiceDialog",
	kind: "onyx.Popup",
	modal: false,
	autoDismiss: false,
	floating: true,
	centered: true,
	scrim: true,
	
	style: "padding: 15px; width: 80%; max-width: 300px",
	
	published: {
		title: "",
		body: "",
		okLabel: $L("Ok"),
		//classes of the ok button, e.g. "onyx-affirmative" for a green one
		okClasses: "onyx-blue",
		cancelLabel: $L("Cancel")
	},
	bindings: [
	    { from: ".title", to: ".$.dialogTitle.content" },
	    { from: ".body", to: ".$.dialogBody.content" },
	    { from: ".okLabel", to: ".$.okButton.content" },
	    { from: ".cancelLabel", to: ".$.cancelButton.content" }
	],
	
	events: {
		onDismiss: "",
		onAction: "",		
	},
	
	components: [
		{name: "dialogTitle", style: "font-weight: bold"},
		{tag: "hr"},
		// Scrolls when long, so the buttons stay on short screens (720x720 Q25).
		// The height is set in px in show(): legacy WebKit ignores vh.
		{name: "dialogBody", allowHtml: true, style: "max-height: 55vh; overflow-y: auto"},
		{components: [
			{name: "okButton", kind: "onyx.Button", style: "margin-top: 10px; margin-right: 5%; width: 45%", ontap: "chooseYes"},
			{name: "cancelButton", kind: "onyx.Button", style: "margin-top: 10px; margin-left: 5%; width: 45%", ontap: "chooseNo"}
		]}
	],
	
	create: function() {
		this.inherited(arguments);
		this.$.okButton.addClass(this.okClasses);
	},

	show: function(data) {
		this.returnData = data;
		// 55% of the window, in px (the vh above is ignored on the Pre3 and TouchPad).
		if (window.innerHeight > 0) {
			this.$.dialogBody.applyStyle("max-height", Math.round(window.innerHeight * 0.55) + "px");
		}
		
		this.inherited(arguments);
	},
	
	chooseNo: function(){
		this.doDismiss();
	},
	
	chooseYes: function(){
		this.doAction({data: this.returnData});
	}
})